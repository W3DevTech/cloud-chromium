import assert from "node:assert/strict";
import { createHash, randomUUID } from "node:crypto";
import { mkdtemp, mkdir, readFile, rm, chmod } from "node:fs/promises";
import { join } from "node:path";
import { tmpdir } from "node:os";

const chrome = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
assert(chrome, "Set CLOUD_CHROME_TEST_CHROME_BINARY to the verified fork bundle Chrome");
assert.equal(process.platform, "linux", "This baseline is scoped to the approved Linux host");
assert(process.env.DISPLAY, "Run under isolated Xvfb");
const expectedSha = process.env.CLOUD_CHROME_TEST_CHROME_SHA256 ??
  "c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8";
assert(/^[a-f0-9]{64}$/.test(expectedSha), "Set a lowercase SHA-256 for the selected Chrome binary");
const chromeSha = createHash("sha256").update(await readFile(chrome)).digest("hex");
assert.equal(chromeSha, expectedSha, "Chrome binary identity changed");
const versionResult = Bun.spawnSync([chrome, "--version"], { stdout: "pipe", stderr: "ignore" });
assert.equal(versionResult.exitCode, 0, "Could not query the verified browser version");
const browserVersion = versionResult.stdout.toString().trim();
const tempRoot = process.env.CLOUD_CHROME_TEST_TEMP_DIR ?? tmpdir();
await mkdir(tempRoot, { recursive: true, mode: 0o700 });
const scratch = await mkdtemp(join(tempRoot, "cloud-chrome-webrtc-eval-"));
await chmod(scratch, 0o700);
const keepArtifacts = process.env.CLOUD_CHROME_TEST_KEEP_ARTIFACTS === "1";
const runId = randomUUID();
const captureTitle = "WP07 Synthetic Capture Tab";
const palette = ["#e6194b", "#3cb44b", "#4363d8", "#ffe119", "#911eb4", "#42d4f4", "#f58231", "#aaffc3"];
const transitionCount = 24;
let signalPeers = { sender: undefined, receiver: undefined };
let signalOpen = { sender: false, receiver: false };

function htmlFor(kind) {
  const wsUrl = `ws://127.0.0.1:${server.port}/signal?role=${kind === "controller" ? "sender" : "receiver"}`;
  if (kind === "source") return `<!doctype html><meta charset="utf-8"><title>${captureTitle}</title>
    <style>
      html,body{margin:0;width:100%;height:100%;overflow:hidden;background:#101010;font:20px sans-serif}
      #sentinel{position:absolute;left:15vw;top:20vh;width:70vw;height:58vh;background:${palette[0]}}
      #advance{position:absolute;left:24px;top:20px;width:220px;height:68px;font:18px sans-serif;z-index:2}
      #tag{position:absolute;right:24px;top:24px;color:white}
    </style>
    <div id="sentinel"></div><button id="advance">Advance synthetic color</button><div id="tag">synthetic fixture</div>
    <script>
      const palette=${JSON.stringify(palette)};
      const channel=new BroadcastChannel(${JSON.stringify("wp07-" + runId)});
      let index=0, clickId=0;
      window.clickProof=[];
      document.querySelector('#advance').addEventListener('click', event=>{
        clickId++;
        index=(index+1)%palette.length;
        const sample={kind:'fixture-click',id:clickId,color:palette[index],wall:Date.now(),trusted:event.isTrusted};
        window.clickProof.push(sample);
        document.querySelector('#sentinel').style.backgroundColor=sample.color;
        channel.postMessage(sample);
      });
      window.captureFixture={title:document.title,initialColor:palette[0],palette};
    </script>`;
  if (kind === "controller") return `<!doctype html><meta charset="utf-8"><title>WP07 sender controller</title>
    <style>body{font:18px sans-serif;padding:24px}button{width:300px;height:80px}#state{white-space:pre-wrap}</style>
    <button id="start">Start tab capture and WebRTC</button><pre id="state">waiting</pre>
    <script>
      const signal=new WebSocket(${JSON.stringify(wsUrl)});
      const channel=new BroadcastChannel(${JSON.stringify("wp07-" + runId)});
      window.startState='waiting';window.startTrusted=false;window.startError='';window.captureSettings=null;window.offerSent=false;
      let pc,trackSender,clickDataChannel;
      function ui(s){window.startState=s;document.querySelector('#state').textContent=s;}
      function waitIceComplete(peer){return new Promise((resolve,reject)=>{
        if(peer.iceGatheringState==='complete')return resolve();
        const timer=setTimeout(()=>reject(new Error('ice-gather-timeout')),12000);
        peer.addEventListener('icegatheringstatechange',()=>{
          if(peer.iceGatheringState==='complete'){clearTimeout(timer);resolve();}
        });
      });}
      signal.addEventListener('open',()=>ui('signaling-ready'));
      signal.addEventListener('error',()=>{window.startError='signaling-error';ui('error');});
      signal.addEventListener('message',async event=>{
        const msg=JSON.parse(event.data);
        try{
          if(msg.kind==='answer'&&pc){await pc.setRemoteDescription(msg.description);ui('connected-answer-applied');}
        }catch(error){window.startError=error?.name||'answer-error';ui('error');}
      });
      channel.addEventListener('message',event=>{
        if(!clickDataChannel||clickDataChannel.readyState!=='open')return;
        clickDataChannel.send(JSON.stringify(event.data));
      });
      document.querySelector('#start').addEventListener('click',async event=>{
        window.startTrusted=event.isTrusted;
        try{
          if(signal.readyState!==WebSocket.OPEN)throw new Error('signaling-not-open');
          const stream=await navigator.mediaDevices.getDisplayMedia({video:{frameRate:30},audio:false});
          const track=stream.getVideoTracks()[0];
          window.captureTrack=track;
          window.captureSettings=track.getSettings();
          pc=new RTCPeerConnection({iceServers:[],iceCandidatePoolSize:0});
          pc.addTrack(track,stream);
          clickDataChannel=pc.createDataChannel('fixture-click-metadata',{ordered:true});
          pc.addEventListener('iceconnectionstatechange',()=>ui('ice-'+pc.iceConnectionState));
          const offer=await pc.createOffer();
          await pc.setLocalDescription(offer);
          await waitIceComplete(pc);
          signal.send(JSON.stringify({kind:'offer',description:pc.localDescription}));
          window.offerSent=true;
          ui('offer-sent');
          window.senderStats=async()=>{
            const reports=await pc.getStats();let outbound=null,codec=null;
            for(const report of reports.values()){
              if(report.type==='outbound-rtp'&&(report.kind==='video'||report.mediaType==='video'))outbound=report;
            }
            if(outbound?.codecId)codec=reports.get(outbound.codecId)?.mimeType||null;
            const settings=window.captureTrack?.getSettings()||{};
            return {trackSettings:{displaySurface:settings.displaySurface||null,width:settings.width||0,
                height:settings.height||0,frameRate:settings.frameRate||0},
              outbound:outbound?{codec,framesEncoded:outbound.framesEncoded||0,bytesSent:outbound.bytesSent||0,
              frameWidth:outbound.frameWidth||0,frameHeight:outbound.frameHeight||0,framesPerSecond:outbound.framesPerSecond||0}:null,
              iceState:pc.iceConnectionState,gatheringState:pc.iceGatheringState};
          };
        }catch(error){window.startError=error?.name||'capture-error';ui('error');}
      });
    </script>`;
  return `<!doctype html><meta charset="utf-8"><title>WP07 WebRTC receiver</title>
    <style>html,body{margin:0;width:100%;height:100%;background:#000;overflow:hidden}video{width:100%;height:100%;object-fit:contain}canvas{display:none}</style>
    <video id="video" autoplay playsinline muted></video><canvas id="sample"></canvas>
    <script>
      const palette=${JSON.stringify(palette)};
      const signal=new WebSocket(${JSON.stringify(wsUrl)});
      const video=document.querySelector('#video'),canvas=document.querySelector('#sample');
      const ctx=canvas.getContext('2d',{willReadFrequently:true});
      window.receiverState={signalReady:false,iceState:'new',videoWidth:0,videoHeight:0,decodedFrames:0,
        initialColor:null,clicks:{},frames:{},transitions:[],error:'',codec:null};
      let pc,dc,nextExpected=1,lastColor=null,lastFrameWall=0;
      function recordIfReady(id){
        const click=window.receiverState.clicks[id],frame=window.receiverState.frames[id];
        if(!click||!frame||click.id!==nextExpected||click.color!==frame.color)return;
        const item={id,color:click.color,trusted:click.trusted,clickWall:click.wall,frameWall:frame.wall,
          latencyMs:frame.wall-click.wall,frameNumber:frame.frameNumber};
        window.receiverState.transitions.push(item);nextExpected++;
      }
      function sampleFrame(now,metadata){
        try{
          if(video.readyState>=2&&video.videoWidth>0){
            canvas.width=video.videoWidth;canvas.height=video.videoHeight;
            ctx.drawImage(video,0,0,canvas.width,canvas.height);
            const x=Math.floor(canvas.width*.5),y=Math.floor(canvas.height*.5);
            const p=ctx.getImageData(x,y,1,1).data;
            let best=null,bestDistance=1e9;
            for(const color of palette){
              const n=parseInt(color.slice(1),16),r=(n>>16)&255,g=(n>>8)&255,b=n&255;
              const distance=Math.abs(p[0]-r)+Math.abs(p[1]-g)+Math.abs(p[2]-b);
              if(distance<bestDistance){bestDistance=distance;best=color;}
            }
            if(bestDistance<105){
              if(window.receiverState.initialColor===null)window.receiverState.initialColor=best;
              if(best!==lastColor){
                lastColor=best;lastFrameWall=Date.now();
                const next=window.receiverState.transitions.length+1;
                const expected=window.receiverState.clicks[next];
                if(expected?.color===best){
                  window.receiverState.frames[next]={color:best,wall:Date.now(),frameNumber:metadata.presentedFrames||0};
                  recordIfReady(next);
                }
              }
            }
            window.receiverState.decodedFrames++;
            window.receiverState.videoWidth=video.videoWidth;window.receiverState.videoHeight=video.videoHeight;
          }
        }catch(error){window.receiverState.error=error?.name||'frame-sample-error';}
        video.requestVideoFrameCallback(sampleFrame);
      }
      signal.addEventListener('open',()=>window.receiverState.signalReady=true);
      signal.addEventListener('error',()=>window.receiverState.error='signal-error');
      signal.addEventListener('message',async event=>{
        const msg=JSON.parse(event.data);
        try{
          if(msg.kind==='offer'){
            pc=new RTCPeerConnection({iceServers:[],iceCandidatePoolSize:0});
            pc.addEventListener('iceconnectionstatechange',()=>window.receiverState.iceState=pc.iceConnectionState);
            pc.addEventListener('track',async e=>{
              video.srcObject=e.streams[0];await video.play();video.requestVideoFrameCallback(sampleFrame);
            });
            pc.addEventListener('datachannel',event=>{
              const data=event.channel;
              data.addEventListener('message',event=>{
                try{
                  const click=JSON.parse(event.data);
                  if(click.kind!=='fixture-click')return;
                  window.receiverState.clicks[click.id]=click;
                  if(lastColor===click.color&&!window.receiverState.frames[click.id])
                  window.receiverState.frames[click.id]={color:click.color,wall:lastFrameWall,frameNumber:window.receiverState.decodedFrames};
                  recordIfReady(click.id);
                }catch(error){window.receiverState.error=error?.name||'data-channel-error';}
              });
            });
            await pc.setRemoteDescription(msg.description);
            const answer=await pc.createAnswer();await pc.setLocalDescription(answer);
            await new Promise((resolve,reject)=>{
              if(pc.iceGatheringState==='complete')return resolve();
              const timer=setTimeout(()=>reject(new Error('ice-gather-timeout')),12000);
              pc.addEventListener('icegatheringstatechange',()=>{
                if(pc.iceGatheringState==='complete'){clearTimeout(timer);resolve();}
              });
            });
            signal.send(JSON.stringify({kind:'answer',description:pc.localDescription}));
            window.collectStats=async()=>{
              const reports=await pc.getStats();let inbound=null,codec=null,pair=null;
              for(const report of reports.values()){
                if(report.type==='inbound-rtp'&&(report.kind==='video'||report.mediaType==='video'))inbound=report;
                if(report.type==='candidate-pair'&&report.state==='succeeded'&&(report.nominated||report.selected))pair=report;
              }
              if(inbound?.codecId)codec=reports.get(inbound.codecId)?.mimeType||null;
              const local=pair?.localCandidateId?reports.get(pair.localCandidateId):null;
              const remote=pair?.remoteCandidateId?reports.get(pair.remoteCandidateId):null;
              return {codec,inbound:inbound?{framesDecoded:inbound.framesDecoded||0,framesReceived:inbound.framesReceived||0,
                bytesReceived:inbound.bytesReceived||0,frameWidth:inbound.frameWidth||0,frameHeight:inbound.frameHeight||0,
                framesPerSecond:inbound.framesPerSecond||0}:null,
                candidateTypes:{local:local?.candidateType||null,remote:remote?.candidateType||null},
                iceState:pc.iceConnectionState};
            };
          }else if(msg.kind==='answer'&&pc){await pc.setRemoteDescription(msg.description);}
        }catch(error){window.receiverState.error=error?.name||'peer-error';}
      });
    </script>`;
}

const server = Bun.serve({
  hostname: "127.0.0.1",
  port: 0,
  fetch(request, instance) {
    const url = new URL(request.url);
    if (url.pathname === "/signal") {
      const role = url.searchParams.get("role");
      if ((role !== "sender" && role !== "receiver") || !instance.upgrade(request, { data: { role } })) {
        return new Response("websocket unavailable", { status: 400 });
      }
      return undefined;
    }
    if (url.pathname === "/source") return new Response(htmlFor("source"), { headers: { "content-type": "text/html" } });
    if (url.pathname === "/controller") return new Response(htmlFor("controller"), { headers: { "content-type": "text/html" } });
    if (url.pathname === "/receiver") return new Response(htmlFor("receiver"), { headers: { "content-type": "text/html" } });
    return new Response("not found", { status: 404 });
  },
  websocket: {
    open(ws) {
      const role = ws.data.role;
      signalPeers[role] = ws;
      signalOpen[role] = true;
    },
    message(ws, message) {
      const other = ws.data.role === "sender" ? signalPeers.receiver : signalPeers.sender;
      if (other?.readyState === WebSocket.OPEN) other.send(message);
    },
    close(ws) {
      const role = ws.data.role;
      if (signalPeers[role] === ws) {
        signalPeers[role] = undefined;
        signalOpen[role] = false;
      }
    },
  },
});

let senderBrowser;
let receiverBrowser;
let senderControl;
let senderSource;
let receiverPage;
const sockets = [];
async function waitFor(fn, label, timeout = 20_000) {
  const deadline = Date.now() + timeout;
  while (Date.now() < deadline) {
    const value = await fn();
    if (value) return value;
    await Bun.sleep(50);
  }
  throw new Error(`timeout:${label}`);
}
async function connectCdp(url) {
  const socket = new WebSocket(url);
  await new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error("cdp-open-timeout")), 10_000);
    socket.addEventListener("open", () => { clearTimeout(timer); resolve(); }, { once: true });
    socket.addEventListener("error", () => { clearTimeout(timer); reject(new Error("cdp-open-error")); }, { once: true });
  });
  sockets.push(socket);
  let nextId = 0;
  const pending = new Map();
  socket.addEventListener("message", event => {
    const message = JSON.parse(String(event.data));
    if (message.id !== undefined) {
      const item = pending.get(message.id);
      if (!item) return;
      pending.delete(message.id);
      if (message.error) item.reject(new Error(`cdp-protocol:${message.error.code ?? "unknown"}`));
      else item.resolve(message.result ?? {});
    }
  });
  socket.addEventListener("close", () => {
    for (const item of pending.values()) item.reject(new Error("cdp-closed"));
    pending.clear();
  });
  return {
    socket,
    call(method, params = {}) {
      const id = ++nextId;
      return new Promise((resolve, reject) => {
        const timer = setTimeout(() => { pending.delete(id); reject(new Error(`cdp-timeout:${method}`)); }, 15_000);
        pending.set(id, { resolve: value => { clearTimeout(timer); resolve(value); }, reject: error => { clearTimeout(timer); reject(error); } });
        socket.send(JSON.stringify({ id, method, params }));
      });
    },
  };
}
async function evaluate(cdp, expression) {
  const result = await cdp.call("Runtime.evaluate", { expression, returnByValue: true, awaitPromise: true });
  if (result.exceptionDetails) throw new Error("renderer-exception");
  return result.result?.value;
}
async function targets(cdpPort) {
  const response = await fetch(`http://127.0.0.1:${cdpPort}/json/list`);
  assert.equal(response.status, 200);
  return await response.json();
}
async function launchBrowser(profile, position, urls, autoSelect = false) {
  await mkdir(profile, { mode: 0o700 });
  const args = [chrome, `--user-data-dir=${profile}`, "--remote-debugging-port=0", "--remote-debugging-address=127.0.0.1",
    "--no-first-run", "--no-default-browser-check", "--disable-background-networking", "--disable-extensions",
    "--disable-component-update", "--remote-allow-origins=*", "--window-size=1040,704", `--window-position=${position},0`,
    ...(typeof process.getuid === "function" && process.getuid() === 0 ? ["--no-sandbox"] : [])];
  if (autoSelect) args.push(`--auto-select-tab-capture-source-by-title=${captureTitle}`);
  args.push(...urls);
  const child = Bun.spawn(args, { stdin: "ignore", stdout: "ignore", stderr: "ignore" });
  const portFile = join(profile, "DevToolsActivePort");
  const port = await waitFor(async () => {
    if (child.exitCode !== null || child.signalCode !== null) throw new Error("chrome-exited-before-debug-port");
    try { return (await readFile(portFile, "utf8")).split("\n", 1)[0]; } catch { return undefined; }
  }, "DevToolsActivePort", 30_000);
  return { child, port: Number(port), profile };
}
async function connectTarget(cdpPort, url) {
  const target = await waitFor(async () => (await targets(cdpPort)).find(item => item.type === "page" && item.url === url), "page-target", 20_000);
  const cdp = await connectCdp(target.webSocketDebuggerUrl);
  await cdp.call("Page.enable");
  await cdp.call("Runtime.enable");
  return { target, cdp };
}
async function clickSelector(cdp, selector) {
  const point = await evaluate(cdp, `(()=>{const e=document.querySelector(${JSON.stringify(selector)});if(!e)return null;const r=e.getBoundingClientRect();return {x:r.left+r.width/2,y:r.top+r.height/2,visible:r.width>0&&r.height>0}})()`);
  assert(point?.visible, `control-not-visible:${selector}`);
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", x: point.x, y: point.y });
  await cdp.call("Input.dispatchMouseEvent", { type: "mousePressed", x: point.x, y: point.y, button: "left", clickCount: 1 });
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseReleased", x: point.x, y: point.y, button: "left", clickCount: 1 });
}
function percentile(values, p) {
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.max(0, Math.ceil(p * sorted.length) - 1)];
}

try {
  const origin = server.url.href.replace(/\/$/, "");
  const sourceUrl = `${origin}/source?run=${runId}`;
  const controllerUrl = `${origin}/controller?run=${runId}`;
  const receiverUrl = `${origin}/receiver?run=${runId}`;
  senderBrowser = await launchBrowser(join(scratch, "sender-profile"), 0, [controllerUrl, sourceUrl], true);
  receiverBrowser = await launchBrowser(join(scratch, "receiver-profile"), 1080, [receiverUrl], false);
  const senderTargets = await targets(senderBrowser.port);
  const receiverTargets = await targets(receiverBrowser.port);
  assert.equal(senderTargets.filter(target => target.type === "page" && target.url.startsWith(sourceUrl)).length, 1);
  assert.equal(senderTargets.filter(target => target.type === "page" && target.url.startsWith(controllerUrl)).length, 1);
  assert.equal(receiverTargets.filter(target => target.type === "page" && target.url.startsWith(receiverUrl)).length, 1);
  ({ cdp: senderControl } = await connectTarget(senderBrowser.port, controllerUrl));
  ({ cdp: senderSource } = await connectTarget(senderBrowser.port, sourceUrl));
  ({ cdp: receiverPage } = await connectTarget(receiverBrowser.port, receiverUrl));
  await waitFor(async () => signalOpen.sender && signalOpen.receiver, "local signaling peers", 20_000);
  await senderControl.call("Page.bringToFront");
  await clickSelector(senderControl, "#start");
  const start = await waitFor(async () => evaluate(senderControl,
    `window.offerSent||!!window.startError ? {state:window.startState,error:window.startError||null,trusted:window.startTrusted,settings:window.captureSettings} : null`),
  "getDisplayMedia offer", 30_000);
  assert.equal(start.error, null, `capture-start-error:${start.error}`);
  assert.equal(start.trusted, true, "getDisplayMedia button click was not trusted");
  assert.equal(start.settings?.displaySurface, "browser", "Captured track is not a browser tab surface");
  const connected = await waitFor(async () => {
    const state = await evaluate(receiverPage,
      `({ice:window.receiverState.iceState,width:window.receiverState.videoWidth,height:window.receiverState.videoHeight,
        initial:window.receiverState.initialColor,error:window.receiverState.error})`);
    return (state.ice === "connected" || state.ice === "completed") && state.width > 0 && state.height > 0 ? state : undefined;
  }, "WebRTC receiver connected", 30_000);
  const firstFrame = await waitFor(async () => {
    const state = await evaluate(receiverPage, "window.receiverState");
    return state?.initialColor === palette[0] && state.decodedFrames > 0 ? state : undefined;
  }, "decoded initial sentinel color", 30_000);
  assert.equal(firstFrame.initialColor, palette[0], "Initial frame did not match the untouched sentinel");
  assert.equal(firstFrame.transitions.length, 0, "A target color was observed before any click");

  const measurements = [];
  const sequenceStarted = Date.now();
  for (let id = 1; id <= transitionCount; id++) {
    await senderSource.call("Page.bringToFront");
    await clickSelector(senderSource, "#advance");
    const click = await waitFor(async () => evaluate(senderSource,
      `window.clickProof.length >= ${id} ? window.clickProof[${id - 1}] : null`), `trusted fixture click ${id}`, 10_000);
    assert.equal(click.id, id);
    assert.equal(click.trusted, true, `fixture click ${id} was not trusted`);
    const state = await waitFor(async () => {
      const receiver = await evaluate(receiverPage, "window.receiverState");
      return receiver?.transitions?.length >= id ? receiver : undefined;
    }, `decoded color transition ${id}`, 15_000);
    const transition = state.transitions[id - 1];
    assert.equal(transition.id, id);
    assert.equal(transition.color, click.color);
    assert.equal(transition.trusted, true);
    assert(transition.latencyMs >= 0 && transition.latencyMs < 10_000, `invalid transition latency ${id}`);
    measurements.push(transition.latencyMs);
  }

  const senderStats = await evaluate(senderControl, "window.senderStats()");
  const receiverStats = await evaluate(receiverPage, "window.collectStats()");
  const sequenceElapsedMs = Date.now() - sequenceStarted;
  assert.equal(senderStats.iceState, "connected");
  assert.equal(receiverStats.iceState, "connected");
  assert.equal(senderStats.trackSettings.displaySurface, "browser");
  assert(senderStats.outbound?.framesEncoded >= transitionCount);
  assert(receiverStats.inbound?.framesDecoded >= transitionCount);
  assert.equal(senderStats.outbound?.codec, receiverStats.codec);
  assert(senderStats.outbound?.codec?.startsWith("video/"));
  assert.equal(senderStats.trackSettings.width, receiverStats.inbound?.frameWidth,
    "Settled capture-track width did not match encoded RTP width");
  assert.equal(senderStats.trackSettings.height, receiverStats.inbound?.frameHeight,
    "Settled capture-track height did not match encoded RTP height");
  assert.equal(receiverStats.candidateTypes.local, "host");
  assert.equal(receiverStats.candidateTypes.remote, "host");
  const result = {
    status: "pass",
    fixture: "synthetic solid-color tab, same-host loopback signaling, no STUN/TURN",
    platform: `${process.platform}/${process.arch}`,
    display: "isolated Xvfb 2200x900x24",
    browserProcesses: 2,
    browserPageTargets: 3,
    browserVersion,
    chromeSha256: chromeSha,
    capturePicker: "--auto-select-tab-capture-source-by-title",
    captureSourceTitle: captureTitle,
    trackDisplaySurface: start.settings.displaySurface,
    trackSettingsAtStart: { width: start.settings.width, height: start.settings.height, frameRate: start.settings.frameRate },
    trackSettingsAtEnd: senderStats.trackSettings,
    iceState: receiverStats.iceState,
    candidateTypes: receiverStats.candidateTypes,
    iceServers: 0,
    codec: senderStats.outbound.codec,
    resolution: { width: receiverStats.inbound.frameWidth, height: receiverStats.inbound.frameHeight },
    requestedFrameRate: 30,
    senderStats: senderStats.outbound,
    receiverStats: receiverStats.inbound,
    trustedColorClicks: transitionCount,
    inputInjection: "CDP Input.dispatchMouseEvent; event.isTrusted checked in captured page",
    decodedColorTransitions: measurements.length,
    latenciesMs: measurements,
    medianMs: percentile(measurements, 0.5),
    p95NearestRankMs: percentile(measurements, 0.95),
    minimumMs: Math.min(...measurements),
    maximumMs: Math.max(...measurements),
    sampleCount: measurements.length,
    sequenceElapsedMs,
    productGrantOrLeaseIntegration: false,
  };
  console.log(JSON.stringify(result));
} finally {
  for (const socket of sockets) socket.close();
  for (const child of [senderBrowser?.child, receiverBrowser?.child]) {
    if (child && child.exitCode === null && child.signalCode === null) child.kill("SIGTERM");
  }
  await Promise.all([senderBrowser?.child?.exited, receiverBrowser?.child?.exited].filter(Boolean));
  server.stop(true);
  if (!keepArtifacts) await rm(scratch, { recursive: true, force: true });
  else console.log(JSON.stringify({ artifacts: scratch }));
}
