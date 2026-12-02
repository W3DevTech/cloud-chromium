import assert from "node:assert/strict";
import { createHash, randomUUID } from "node:crypto";
import { execFileSync } from "node:child_process";
import { chmod, mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { tmpdir } from "node:os";
const chrome = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
assert(
  chrome,
  "Set CLOUD_CHROME_TEST_CHROME_BINARY to the verified fork bundle Chrome",
);
assert.equal(
  process.platform,
  "linux",
  "This comparison is scoped to the approved Linux host",
);
assert(process.env.DISPLAY, "Run under isolated Xvfb");
const networkProfile = process.env.CLOUD_CHROME_TEST_NETWORK_PROFILE ?? "none";
assert(
  ["none", "baseline", "per-transport-netem"].includes(networkProfile),
  "Unknown network profile",
);
const fixturePort = Number(process.env.CLOUD_CHROME_TEST_SERVER_PORT ?? 0);
assert(
  Number.isInteger(fixturePort) && fixturePort >= 0 && fixturePort <= 65535,
  "Fixture server port must be a valid TCP port",
);
let networkNamespace = null;
if (networkProfile !== "none") {
  assert.equal(process.env.CLOUD_CHROME_TEST_NETWORK_ISOLATED, "1");
  const namespace = execFileSync("readlink", ["/proc/self/ns/net"], {
    encoding: "utf8",
  }).trim();
  const initNamespace = execFileSync("readlink", ["/proc/1/ns/net"], {
    encoding: "utf8",
  }).trim();
  assert.notEqual(namespace, initNamespace, "Expected a private network namespace");
  const interfaces = JSON.parse(execFileSync("ip", ["-j", "link", "show"], {
    encoding: "utf8",
  }));
  assert.deepEqual(
    interfaces.map((item) => item.ifname).sort(),
    ["dummy0", "lo"],
  );
  assert.match(execFileSync("ip", ["route", "get", "192.0.2.2"], {
    encoding: "utf8",
  }), /^local 192\.0\.2\.2 dev lo/m);
  assert.match(execFileSync("ip", ["route", "show", "default"], {
    encoding: "utf8",
  }), /^default dev dummy0\b/m);
  networkNamespace = {
    inode: namespace,
    interfaces: ["lo", "dummy0"],
    syntheticHostCandidate: "192.0.2.2",
    candidateRoute: "local via lo",
    defaultRoute: "dummy0 only; no peer or gateway",
  };
}
const expectedSha =
  process.env.CLOUD_CHROME_TEST_CHROME_SHA256 ??
  "c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8";
assert(
  /^[a-f0-9]{64}$/.test(expectedSha),
  "Set a lowercase SHA-256 for the selected Chrome binary",
);
const chromeSha = createHash("sha256")
  .update(await readFile(chrome))
  .digest("hex");
assert.equal(chromeSha, expectedSha, "Chrome binary identity changed");
const version = Bun.spawnSync([chrome, "--version"], {
  stdout: "pipe",
  stderr: "ignore",
});
assert.equal(version.exitCode, 0);
const browserVersion = version.stdout.toString().trim();
const tempRoot = process.env.CLOUD_CHROME_TEST_TEMP_DIR ?? tmpdir();
await mkdir(tempRoot, { recursive: true, mode: 0o700 });
const scratch = await mkdtemp(
  join(tempRoot, "cloud-chrome-transport-compare-"),
);
await chmod(scratch, 0o700);
const keepArtifacts = process.env.CLOUD_CHROME_TEST_KEEP_ARTIFACTS === "1";
const runId = randomUUID();
const title = "WP07 Synthetic Capture Tab";
const palette = [
  "#e6194b",
  "#3cb44b",
  "#4363d8",
  "#ffe119",
  "#911eb4",
  "#42d4f4",
  "#f58231",
  "#aaffc3",
];
const scrollRows = Array.from(
  { length: 28 },
  (_, i) => `<div>Scroll fixture row ${String(i + 1).padStart(2, "0")}</div>`,
).join("");
const clickCount = 24;
const peers = new Map();
const peerReady = new Map();
const sockets = [];
const browsers = [];
const videoSocketPayloadBytes = { text: 0, binary: 0 };
let server;
let mediaNetemApplied = false;
let networkStart = null;
let qdiscStart = null;
let networkMetrics = null;
function readLoopbackCounters() {
  return JSON.parse(
    execFileSync("ip", ["-s", "-j", "link", "show", "dev", "lo"], {
      encoding: "utf8",
    }),
  )[0].stats64;
}
function readQdiscCounters() {
  return JSON.parse(
    execFileSync("tc", ["-s", "-j", "qdisc", "show", "dev", "lo"], {
      encoding: "utf8",
    }),
  );
}
function verifyCandidateRoute(address) {
  assert(address && !address.endsWith(".local"), "Expected a resolved ICE host address");
  const args = address.includes(":")
    ? ["-6", "route", "get", address]
    : ["route", "get", address];
  const route = execFileSync("ip", args, { encoding: "utf8" });
  assert.match(route, /\bdev lo\b/, `ICE candidate did not route through loopback: ${route}`);
  return { family: address.includes(":") ? "ipv6" : "ipv4", routeDevice: "lo" };
}
function startMediaNetem(port) {
  const existing = execFileSync("tc", ["qdisc", "show", "dev", "lo"], {
    encoding: "utf8",
  });
  assert.match(existing, /^qdisc noqueue .* root/m);
  const prioMap = Array(16).fill("2");
  execFileSync("tc", [
    "qdisc", "add", "dev", "lo", "root", "handle", "1:", "prio",
    "bands", "3", "priomap", ...prioMap,
  ]);
  mediaNetemApplied = true;
  execFileSync("tc", [
    "qdisc", "add", "dev", "lo", "parent", "1:1", "handle", "10:",
    "netem", "rate", "1024kbit", "delay", "50ms", "loss", "0.5%",
  ]);
  execFileSync("tc", [
    "qdisc", "add", "dev", "lo", "parent", "1:2", "handle", "20:",
    "netem", "rate", "1024kbit", "delay", "50ms", "loss", "0.5%",
  ]);
  for (const protocol of ["ip", "ipv6"]) {
    const priority = protocol === "ip" ? 10 : 20;
    execFileSync("tc", [
      "filter", "add", "dev", "lo", "parent", "1:", "protocol", protocol,
      "prio", String(priority), "flower", "ip_proto", "udp", "flowid", "1:1",
    ]);
    execFileSync("tc", [
      "filter", "add", "dev", "lo", "parent", "1:", "protocol", protocol,
      "prio", String(priority + 1), "flower", "ip_proto", "tcp", "src_port",
      String(port), "flowid", "1:2",
    ]);
    execFileSync("tc", [
      "filter", "add", "dev", "lo", "parent", "1:", "protocol", protocol,
      "prio", String(priority + 2), "flower", "ip_proto", "tcp", "dst_port",
      String(port), "flowid", "1:2",
    ]);
  }
  return readQdiscCounters();
}
function stopMediaNetem() {
  if (!mediaNetemApplied) return;
  execFileSync("tc", ["qdisc", "del", "dev", "lo", "root"]);
  mediaNetemApplied = false;
}
function makeCertificate() {
  const key = join(scratch, "fixture-key.pem");
  const cert = join(scratch, "fixture-cert.pem");
  execFileSync(
    "openssl",
    [
      "req",
      "-x509",
      "-newkey",
      "rsa:2048",
      "-nodes",
      "-days",
      "1",
      "-subj",
      "/CN=127.0.0.1",
      "-addext",
      "subjectAltName=IP:127.0.0.1",
      "-keyout",
      key,
      "-out",
      cert,
    ],
    { stdio: "ignore" },
  );
  const pubkey = execFileSync("openssl", [
    "x509",
    "-in",
    cert,
    "-pubkey",
    "-noout",
  ]);
  const der = execFileSync("openssl", ["pkey", "-pubin", "-outform", "DER"], {
    input: pubkey,
  });
  const spkiPin = createHash("sha256").update(der).digest("base64");
  return { key, cert, spkiPin };
}
const tlsFixture = makeCertificate();
await chmod(tlsFixture.key, 0o600);
function signalWs(role) {
  return `wss://127.0.0.1:${server.port}/signal?role=${role}`;
}
function videoWs(role) {
  return `wss://127.0.0.1:${server.port}/video?role=${role}`;
}

function html(strings, ...values) {
  return strings.reduce(
    (result, part, index) => result + part + (values[index] ?? ""),
    "",
  );
}

function htmlFor(kind) {
  if (kind === "source")
    return html`<!doctype html><meta charset="utf-8" /><title>${title}</title>
      <style>
        html,
        body {
          margin: 0;
          width: 100%;
          height: 100%;
          overflow: hidden;
          background: #101010;
          font: 20px sans-serif;
        }
        #sentinel {
          position: absolute;
          left: 15vw;
          top: 22vh;
          width: 70vw;
          height: 42vh;
          background: ${palette[0]};
          z-index: 1;
        }
        #advance {
          position: absolute;
          left: 24px;
          top: 20px;
          width: 220px;
          height: 68px;
          font: 18px sans-serif;
          z-index: 4;
        }
        #text-quality {
          position: absolute;
          left: 20px;
          top: 112px;
          width: 450px;
          height: 54px;
          padding: 2px;
          background: #fff;
          color: #000;
          z-index: 3;
        }
        #tiny {
          height: 22px;
          font: 12px/20px monospace;
          white-space: nowrap;
        }
        #regular {
          height: 26px;
          font: 16px/24px sans-serif;
          white-space: nowrap;
        }
        #scrollbox {
          position: absolute;
          left: 20px;
          bottom: 12px;
          width: 320px;
          height: 140px;
          overflow: auto;
          background: #fff;
          color: #111;
          z-index: 3;
          font: 14px/22px sans-serif;
        }
        #scroll-content {
          padding: 4px;
        }
      </style>
      <div id="sentinel"></div>
      <button id="advance">Advance synthetic color</button>
      <div id="text-quality">
        <div id="tiny">Cloud viewer 0123456789 AaBb</div>
        <div id="regular">Readable 16px control status 6789</div>
      </div>
      <div id="scrollbox"><div id="scroll-content">${scrollRows}</div></div>
      <script>
        const palette = ${JSON.stringify(palette)};
        const channel = new BroadcastChannel(
          ${JSON.stringify(`wp07-${runId}`)},
        );
        let index = 0,
          clickId = 0;
        window.clickProof = [];
        document
          .querySelector("#advance")
          .addEventListener("click", (event) => {
            clickId++;
            index = (index + 1) % palette.length;
            const sample = {
              kind: "fixture-click",
              id: clickId,
              color: palette[index],
              wall: Date.now(),
              trusted: event.isTrusted,
            };
            window.clickProof.push(sample);
            document.querySelector("#sentinel").style.backgroundColor =
              sample.color;
            channel.postMessage(sample);
          });
        window.scrollProof = null;
        document
          .querySelector("#scrollbox")
          .addEventListener("scroll", (event) => {
            window.scrollProof = {
              top: event.currentTarget.scrollTop,
              wall: Date.now(),
              trusted: event.isTrusted,
            };
          });
        window.captureFixture = {
          title: document.title,
          initialColor: palette[0],
          palette,
        };
      </script>`;
  if (kind === "controller")
    return html`<!doctype html><meta charset="utf-8" /><title>
        WP07 sender controller
      </title>
      <style>
        body {
          font: 18px sans-serif;
          padding: 24px;
        }
        button {
          width: 300px;
          height: 80px;
        }
        #state {
          white-space: pre-wrap;
        }
      </style>
      <button id="start">Start tab capture and both transports</button>
      <pre id="state">waiting</pre>
      <script>
        const signal = new WebSocket(${JSON.stringify(signalWs("sender"))});
        const videoSocket = new WebSocket(${JSON.stringify(videoWs("sender"))});
        const channel = new BroadcastChannel(
          ${JSON.stringify(`wp07-${runId}`)},
        );
        window.startState = "waiting";
        window.startTrusted = false;
        window.startError = "";
        window.captureSettings = null;
        window.offerSent = false;
        window.videoStats = {
          chunks: 0,
          bytes: 0,
          skippedForBackpressure: 0,
          errors: [],
          inputFrameSize: null,
          encodedSize: { width: 0, height: 0 },
        };
        let pc, track, clickDataChannel;
        function ui(s) {
          window.startState = s;
          document.querySelector("#state").textContent = s;
        }
        function waitIceComplete(peer) {
          return new Promise((resolve, reject) => {
            if (peer.iceGatheringState === "complete") return resolve();
            const timer = setTimeout(
              () => reject(new Error("ice-gather-timeout")),
              12000,
            );
            peer.addEventListener("icegatheringstatechange", () => {
              if (peer.iceGatheringState === "complete") {
                clearTimeout(timer);
                resolve();
              }
            });
          });
        }
        signal.addEventListener("open", () => ui("signaling-ready"));
        for (const socket of [signal, videoSocket])
          socket.addEventListener("error", () => {
            window.startError = "secure-websocket-error";
            ui("error");
          });
        signal.addEventListener("message", async (event) => {
          const message = JSON.parse(event.data);
          try {
            if (message.kind === "answer" && pc) {
              await pc.setRemoteDescription(message.description);
              ui("connected-answer-applied");
            }
          } catch (error) {
            window.startError = error?.name || "answer-error";
            ui("error");
          }
        });
        channel.addEventListener("message", (event) => {
          if (clickDataChannel?.readyState === "open")
            clickDataChannel.send(JSON.stringify(event.data));
          if (videoSocket.readyState === WebSocket.OPEN)
            videoSocket.send(JSON.stringify({ ...event.data, kind: "click" }));
        });
        async function sendEncodedVideo(capturedTrack) {
          try {
            if (
              !("MediaStreamTrackProcessor" in window) ||
              !("VideoEncoder" in window)
            )
              throw new Error("webcodecs-encoder-unavailable");
            if (videoSocket.readyState !== WebSocket.OPEN)
              throw new Error("video-socket-not-open");
            const width = 800,
              height = 600;
            const requested = {
              codec: "vp8",
              width,
              height,
              bitrate: 1000000,
              framerate: 30,
              latencyMode: "realtime",
            };
            const support = await VideoEncoder.isConfigSupported(requested);
            if (!support.supported) throw new Error("vp8-encoder-unsupported");
            videoSocket.send(
              JSON.stringify({
                kind: "config",
                config: {
                  codec: support.config.codec,
                  codedWidth: width,
                  codedHeight: height,
                },
              }),
            );
            let submitted = 0;
            const encoder = new VideoEncoder({
              output(chunk, metadata) {
                try {
                  if (videoSocket.readyState !== WebSocket.OPEN) return;
                  const data = new Uint8Array(chunk.byteLength);
                  chunk.copyTo(data);
                  const packet = new Uint8Array(data.byteLength + 13),
                    view = new DataView(packet.buffer);
                  packet[0] = chunk.type === "key" ? 1 : 0;
                  view.setBigInt64(1, BigInt(chunk.timestamp), false);
                  view.setUint32(9, data.byteLength, false);
                  packet.set(data, 13);
                  videoSocket.send(packet);
                  window.videoStats.chunks++;
                  window.videoStats.bytes += data.byteLength;
                  if (metadata.decoderConfig) {
                    window.videoStats.encodedSize = {
                      width: metadata.decoderConfig.codedWidth || 0,
                      height: metadata.decoderConfig.codedHeight || 0,
                    };
                  }
                } catch (error) {
                  window.videoStats.errors.push(
                    error?.name || "video-send-error",
                  );
                }
              },
              error(error) {
                window.videoStats.errors.push(
                  error?.name || "video-encode-error",
                );
              },
            });
            encoder.configure(support.config);
            const canvas = new OffscreenCanvas(width, height),
              ctx = canvas.getContext("2d", { alpha: false });
            const processor = new MediaStreamTrackProcessor({
              track: capturedTrack,
            });
            const reader = processor.readable.getReader();
            while (true) {
              const { value: frame, done } = await reader.read();
              if (done) break;
              try {
                if (videoSocket.readyState !== WebSocket.OPEN) continue;
                if (
                  videoSocket.bufferedAmount > 524288 ||
                  encoder.encodeQueueSize > 2
                ) {
                  window.videoStats.skippedForBackpressure++;
                  continue;
                }
                window.videoStats.inputFrameSize = window.videoStats
                  .inputFrameSize || {
                  width: frame.displayWidth,
                  height: frame.displayHeight,
                };
                ctx.drawImage(frame, 0, 0, width, height);
                const normalized = new VideoFrame(canvas, {
                  timestamp: frame.timestamp,
                });
                encoder.encode(normalized, { keyFrame: submitted % 30 === 0 });
                normalized.close();
                submitted++;
              } finally {
                frame.close();
              }
            }
            await encoder.flush();
            encoder.close();
          } catch (error) {
            window.videoStats.errors.push(error?.name || "video-encode-error");
          }
        }
        document
          .querySelector("#start")
          .addEventListener("click", async (event) => {
            window.startTrusted = event.isTrusted;
            try {
              if (
                signal.readyState !== WebSocket.OPEN ||
                videoSocket.readyState !== WebSocket.OPEN
              )
                throw new Error("secure-sockets-not-open");
              const stream = await navigator.mediaDevices.getDisplayMedia({
                video: { frameRate: 30 },
                audio: false,
              });
              track = stream.getVideoTracks()[0];
              window.captureTrack = track;
              window.captureSettings = track.getSettings();
              void sendEncodedVideo(track.clone());
              pc = new RTCPeerConnection({
                iceServers: [],
                iceCandidatePoolSize: 0,
              });
              window.connectionDiagnostics = () => ({
                iceState: pc.iceConnectionState,
                gatheringState: pc.iceGatheringState,
                signalingState: pc.signalingState,
                connectionState: pc.connectionState,
              });
              const rtcTrack = track.clone();
              const rtcStream = new MediaStream([rtcTrack]);
              const rtcSender = pc.addTrack(rtcTrack, rtcStream);
              const rtcParameters = rtcSender.getParameters();
              rtcParameters.encodings = rtcParameters.encodings || [{}];
              rtcParameters.encodings[0].maxBitrate = 1000000;
              rtcParameters.encodings[0].maxFramerate = 30;
              await rtcSender.setParameters(rtcParameters);
              clickDataChannel = pc.createDataChannel(
                "fixture-click-metadata",
                { ordered: true },
              );
              pc.addEventListener("iceconnectionstatechange", () =>
                ui("ice-" + pc.iceConnectionState),
              );
              const offer = await pc.createOffer();
              await pc.setLocalDescription(offer);
              await waitIceComplete(pc);
              signal.send(
                JSON.stringify({
                  kind: "offer",
                  description: pc.localDescription,
                }),
              );
              window.offerSent = true;
              ui("offer-sent");
              window.senderStats = async () => {
                const reports = await pc.getStats();
                let out = null,
                  codec = null;
                for (const report of reports.values())
                  if (
                    report.type === "outbound-rtp" &&
                    (report.kind === "video" || report.mediaType === "video")
                  )
                    out = report;
                if (out?.codecId)
                  codec = reports.get(out.codecId)?.mimeType || null;
                const settings = track.getSettings();
                return {
                  trackSettings: {
                    displaySurface: settings.displaySurface || null,
                    width: settings.width || 0,
                    height: settings.height || 0,
                    frameRate: settings.frameRate || 0,
                  },
                  outbound: out
                    ? {
                        codec,
                        framesEncoded: out.framesEncoded || 0,
                        bytesSent: out.bytesSent || 0,
                        frameWidth: out.frameWidth || 0,
                        frameHeight: out.frameHeight || 0,
                        framesPerSecond: out.framesPerSecond || 0,
                      }
                    : null,
                  iceState: pc.iceConnectionState,
                };
              };
            } catch (error) {
              window.startError =
                (error?.name || "capture-error") + ": " + (error?.message || "");
              ui("error");
            }
          });
      </script>`;
  if (kind === "video")
    return html`<!doctype html><meta charset="utf-8" /><title>
        WP07 paired video receivers
      </title>
      <style>
        html,
        body {
          margin: 0;
          width: 100%;
          height: 100%;
          background: #111;
          color: #fff;
          overflow: hidden;
          font: 14px sans-serif;
        }
        #views {
          height: 100%;
          display: flex;
        }
        section {
          width: 50%;
          height: 100%;
          display: flex;
          flex-direction: column;
          align-items: center;
        }
        h1 {
          height: 24px;
          margin: 4px;
          font-size: 14px;
        }
        video,
        canvas {
          width: 100%;
          height: calc(100% - 32px);
          object-fit: contain;
          background: #000;
        }
      </style>
      <div id="views">
        <section>
          <h1>Direct WebRTC</h1>
          <video id="rtc-video" autoplay playsinline muted></video
          ><canvas id="rtc-sample" hidden></canvas>
        </section>
        <section>
          <h1>VP8 over secure WebSocket</h1>
          <canvas id="wss-video" width="800" height="600"></canvas>
        </section>
      </div>
      <script>
        const palette = ${JSON.stringify(palette)};
        const signal = new WebSocket(${JSON.stringify(signalWs("receiver"))});
        const videoWs = new WebSocket(${JSON.stringify(videoWs("receiver"))});
        videoWs.binaryType = "arraybuffer";
        const video = document.querySelector("#rtc-video"),
          sample = document.querySelector("#rtc-sample"),
          sctx = sample.getContext("2d", { willReadFrequently: true });
        const wcanvas = document.querySelector("#wss-video"),
          wctx = wcanvas.getContext("2d", { willReadFrequently: true });
        const beforeCanvas = document.createElement("canvas"),
          afterCanvas = document.createElement("canvas");
        const bctx = beforeCanvas.getContext("2d", {
            willReadFrequently: true,
          }),
          actx = afterCanvas.getContext("2d", { willReadFrequently: true });
        window.receiverState = {
          signalReady: false,
          videoSocketOpen: false,
          iceState: "new",
          videoWidth: 0,
          videoHeight: 0,
          decodedFrames: 0,
          initialColor: null,
          inputFrameSize: null,
          clicks: {},
          transitions: [],
          error: "",
          codec: null,
          trackEvent: null,
        };
        window.wssState = {
          clicks: {},
          transitions: [],
          framesDecoded: 0,
          bytesReceived: 0,
          decodeErrors: 0,
          skippedFrames: 0,
          initialColor: null,
          error: "",
          codec: null,
          width: 0,
          height: 0,
        };
        let pc, decoder;
        function nearest(ctx, w, h, threshold) {
          const p = ctx.getImageData(w >> 1, h >> 1, 1, 1).data;
          let best = null,
            dmin = 1e9;
          for (const color of palette) {
            const n = parseInt(color.slice(1), 16),
              r = (n >> 16) & 255,
              g = (n >> 8) & 255,
              b = n & 255;
            const d =
              Math.abs(p[0] - r) + Math.abs(p[1] - g) + Math.abs(p[2] - b);
            if (d < dmin) {
              dmin = d;
              best = color;
            }
          }
          return dmin < threshold ? best : null;
        }
        function record(state, id, color, wall) {
          const click = state.clicks[id];
          if (
            !click ||
            click.color !== color ||
            id !== state.transitions.length + 1
          )
            return;
          state.transitions.push({
            id,
            color,
            trusted: click.trusted,
            clickWall: click.wall,
            frameWall: wall,
            latencyMs: wall - click.wall,
          });
        }
        async function loadReference(ctx, data) {
          const image = new Image();
          await new Promise((resolve, reject) => {
            image.onload = resolve;
            image.onerror = reject;
            image.src = "data:image/png;base64," + data;
          });
          ctx.canvas.width = image.naturalWidth;
          ctx.canvas.height = image.naturalHeight;
          ctx.drawImage(image, 0, 0);
        }
        window.setReferences = async (before, after) => {
          await Promise.all([
            loadReference(bctx, before),
            loadReference(actx, after),
          ]);
          return { width: afterCanvas.width, height: afterCanvas.height };
        };
        function mae(ctxA, ctxB, x, y, width, height) {
          let total = 0,
            count = 0;
          const a = ctxA.getImageData(x, y, width, height).data,
            b = ctxB.getImageData(x, y, width, height).data;
          for (let i = 0; i < a.length; i += 4) {
            total +=
              Math.abs(a[i] - b[i]) +
              Math.abs(a[i + 1] - b[i + 1]) +
              Math.abs(a[i + 2] - b[i + 2]);
            count += 3;
          }
          return total / count;
        }
        function refreshRtcImage() {
          if (video.readyState >= 2 && video.videoWidth > 0) {
            sctx.canvas.width = 800;
            sctx.canvas.height = 600;
            sctx.drawImage(video, 0, 0, 800, 600);
          }
        }
        window.measureScroll = () => {
          refreshRtcImage();
          return {
            referenceDelta: mae(bctx, actx, 20, 448, 320, 140),
            webrtcBefore: mae(sctx, bctx, 20, 448, 320, 140),
            webrtcAfter: mae(sctx, actx, 20, 448, 320, 140),
            wssBefore: mae(wctx, bctx, 20, 448, 320, 140),
            wssAfter: mae(wctx, actx, 20, 448, 320, 140),
          };
        };
        window.measureText = () => {
          refreshRtcImage();
          function score(x, y, width, height) {
            const a = bctx.getImageData(x, y, width, height).data,
              c = (ctx) => ctx.getImageData(x, y, width, height).data;
            const receivedRtc = c(sctx),
              receivedWss = c(wctx);
            let refBlack = 0,
              rtcBlack = 0,
              wssBlack = 0,
              rtcMatch = 0,
              wssMatch = 0;
            for (let i = 0; i < a.length; i += 4) {
              const ref = (a[i] + a[i + 1] + a[i + 2]) / 3 < 180,
                rv =
                  (receivedRtc[i] + receivedRtc[i + 1] + receivedRtc[i + 2]) /
                    3 <
                  180,
                wv =
                  (receivedWss[i] + receivedWss[i + 1] + receivedWss[i + 2]) /
                    3 <
                  180;
              if (ref) refBlack++;
              if (rv) rtcBlack++;
              if (wv) wssBlack++;
              if (ref && rv) rtcMatch++;
              if (ref && wv) wssMatch++;
            }
            return {
              referenceGlyphPixels: refBlack,
              webrtc: {
                precision: rtcBlack ? rtcMatch / rtcBlack : 0,
                recall: refBlack ? rtcMatch / refBlack : 0,
              },
              wss: {
                precision: wssBlack ? wssMatch / wssBlack : 0,
                recall: refBlack ? wssMatch / refBlack : 0,
              },
            };
          }
          return {
            font12: score(22, 114, 446, 22),
            font16: score(22, 136, 446, 26),
          };
        };
        async function observeRtcTrack(track) {
          try {
            if (!("MediaStreamTrackProcessor" in window))
              throw new Error("rtc-frame-processor-unavailable");
            const processor = new MediaStreamTrackProcessor({
                track: track.clone(),
              }),
              reader = processor.readable.getReader();
            while (true) {
              const { value: frame, done } = await reader.read();
              if (done) break;
              try {
                window.receiverState.inputFrameSize = window.receiverState
                  .inputFrameSize || {
                  width: frame.displayWidth,
                  height: frame.displayHeight,
                };
                sctx.canvas.width = 800;
                sctx.canvas.height = 600;
                sctx.drawImage(frame, 0, 0, 800, 600);
                const color = nearest(sctx, 800, 600, 110),
                  wall = Date.now();
                if (window.receiverState.initialColor === null && color)
                  window.receiverState.initialColor = color;
                if (color)
                  record(
                    window.receiverState,
                    window.receiverState.transitions.length + 1,
                    color,
                    wall,
                  );
                window.receiverState.decodedFrames++;
                window.receiverState.videoWidth = 800;
                window.receiverState.videoHeight = 600;
              } finally {
                frame.close();
              }
            }
          } catch (error) {
            window.receiverState.error =
              error?.name || "rtc-frame-processor-error";
          }
        }
        function decodedFrame(frame) {
          try {
            wctx.drawImage(frame, 0, 0, wcanvas.width, wcanvas.height);
            const color = nearest(wctx, wcanvas.width, wcanvas.height, 150),
              wall = Date.now();
            if (window.wssState.initialColor === null && color)
              window.wssState.initialColor = color;
            if (color)
              record(
                window.wssState,
                window.wssState.transitions.length + 1,
                color,
                wall,
              );
            window.wssState.framesDecoded++;
            window.wssState.width = frame.displayWidth;
            window.wssState.height = frame.displayHeight;
          } catch (error) {
            window.wssState.error = error?.name || "wss-frame-render-error";
          } finally {
            frame.close();
          }
        }
        signal.addEventListener(
          "open",
          () => (window.receiverState.signalReady = true),
        );
        signal.addEventListener(
          "error",
          () => (window.receiverState.error = "signal-error"),
        );
        videoWs.addEventListener(
          "open",
          () => (window.receiverState.videoSocketOpen = true),
        );
        videoWs.addEventListener(
          "error",
          () => (window.wssState.error = "secure-websocket-error"),
        );
        videoWs.addEventListener("message", (event) => {
          try {
            if (typeof event.data === "string") {
              const msg = JSON.parse(event.data);
              if (msg.kind === "click") {
                window.wssState.clicks[msg.id] = msg;
                return;
              }
              if (msg.kind === "config") {
                window.wssState.codec = msg.config.codec;
                decoder = new VideoDecoder({
                  output: decodedFrame,
                  error: (error) =>
                    (window.wssState.error =
                      error?.name || "video-decode-error"),
                });
                decoder.configure(msg.config);
                return;
              }
              return;
            }
            const packet = new Uint8Array(event.data);
            if (packet.byteLength < 14 || !decoder)
              throw new Error("invalid-video-chunk");
            const view = new DataView(
                packet.buffer,
                packet.byteOffset,
                packet.byteLength,
              ),
              size = view.getUint32(9, false);
            if (size !== packet.byteLength - 13)
              throw new Error("video-chunk-size-mismatch");
            const chunk = new EncodedVideoChunk({
              type: packet[0] ? "key" : "delta",
              timestamp: Number(view.getBigInt64(1, false)),
              data: packet.subarray(13),
            });
            if (decoder.decodeQueueSize > 2) {
              window.wssState.skippedFrames++;
              return;
            }
            decoder.decode(chunk);
            window.wssState.bytesReceived += size;
          } catch (error) {
            window.wssState.decodeErrors++;
            window.wssState.error = error?.name || "video-decode-error";
          }
        });
        videoWs.addEventListener("message", (event) => {
          if (typeof event.data !== "string") return;
          try {
            const m = JSON.parse(event.data);
            if (m.kind === "click") window.receiverState.clicks[m.id] = m;
          } catch {}
        });
        signal.addEventListener("message", async (event) => {
          const msg = JSON.parse(event.data);
          try {
            if (msg.kind === "offer") {
              pc = new RTCPeerConnection({
                iceServers: [],
                iceCandidatePoolSize: 0,
              });
              pc.addEventListener(
                "iceconnectionstatechange",
                () => (window.receiverState.iceState = pc.iceConnectionState),
              );
              pc.addEventListener("track", async (e) => {
                window.receiverState.trackEvent = {
                  streams: e.streams.length,
                  readyState: e.track.readyState,
                };
                video.srcObject = e.streams[0] || new MediaStream([e.track]);
                void observeRtcTrack(e.track);
                try {
                  await video.play();
                } catch (error) {
                  window.receiverState.error =
                    error?.name || "rtc-video-play-error";
                }
              });
              pc.addEventListener("datachannel", (e) =>
                e.channel.addEventListener("message", (event) => {
                  try {
                    const c = JSON.parse(event.data);
                    if (c.kind === "fixture-click")
                      window.receiverState.clicks[c.id] = c;
                  } catch {}
                }),
              );
              await pc.setRemoteDescription(msg.description);
              const answer = await pc.createAnswer();
              await pc.setLocalDescription(answer);
              await new Promise((resolve, reject) => {
                if (pc.iceGatheringState === "complete") return resolve();
                const timer = setTimeout(
                  () => reject(new Error("ice-gather-timeout")),
                  12000,
                );
                pc.addEventListener("icegatheringstatechange", () => {
                  if (pc.iceGatheringState === "complete") {
                    clearTimeout(timer);
                    resolve();
                  }
                });
              });
              signal.send(
                JSON.stringify({
                  kind: "answer",
                  description: pc.localDescription,
                }),
              );
              window.collectStats = async () => {
                const reports = await pc.getStats();
                let inbound = null,
                  codec = null,
                  pair = null;
                for (const report of reports.values()) {
                  if (
                    report.type === "inbound-rtp" &&
                    (report.kind === "video" || report.mediaType === "video")
                  )
                    inbound = report;
                  if (
                    report.type === "candidate-pair" &&
                    report.state === "succeeded" &&
                    (report.nominated || report.selected)
                  )
                    pair = report;
                }
                if (inbound?.codecId)
                  codec = reports.get(inbound.codecId)?.mimeType || null;
                const local = pair?.localCandidateId
                    ? reports.get(pair.localCandidateId)
                    : null,
                  remote = pair?.remoteCandidateId
                    ? reports.get(pair.remoteCandidateId)
                    : null;
                return {
                  codec,
                  inbound: inbound
                    ? {
                        framesDecoded: inbound.framesDecoded || 0,
                        bytesReceived: inbound.bytesReceived || 0,
                        width: inbound.frameWidth || 0,
                        height: inbound.frameHeight || 0,
                      }
                    : null,
                  candidateTypes: {
                    local: local?.candidateType || null,
                    remote: remote?.candidateType || null,
                  },
                  selectedCandidatePair: pair
                    ? {
                        localAddress:
                          local?.address || local?.ip || null,
                        remoteAddress:
                          remote?.address || remote?.ip || null,
                        localProtocol: local?.protocol || null,
                        remoteProtocol: remote?.protocol || null,
                        localNetworkType: local?.networkType || null,
                        remoteNetworkType: remote?.networkType || null,
                      }
                    : null,
                  iceState: pc.iceConnectionState,
                };
              };
              window.diagnoseRtc = async () => {
                const reports = await pc.getStats();
                return {
                  iceState: pc.iceConnectionState,
                  gatheringState: pc.iceGatheringState,
                  signalingState: pc.signalingState,
                  connectionState: pc.connectionState,
                  candidates: [...reports.values()]
                    .filter((report) => report.type.endsWith("-candidate"))
                    .map((report) => ({
                      type: report.type,
                      address: report.address || report.ip || null,
                      protocol: report.protocol || null,
                      candidateType: report.candidateType || null,
                      networkType: report.networkType || null,
                    })),
                  pairs: [...reports.values()]
                    .filter((report) => report.type === "candidate-pair")
                    .map((report) => ({
                      state: report.state,
                      nominated: report.nominated || report.selected || false,
                      bytesSent: report.bytesSent || 0,
                      bytesReceived: report.bytesReceived || 0,
                      localCandidateId: report.localCandidateId || null,
                      remoteCandidateId: report.remoteCandidateId || null,
                    })),
                };
              };
            } else if (msg.kind === "answer" && pc)
              await pc.setRemoteDescription(msg.description);
          } catch (error) {
            window.receiverState.error = error?.name || "rtc-peer-error";
          }
        });
      </script>`;
  throw new Error(`unknown fixture: ${kind}`);
}

async function waitFor(fn, label, timeout = 20_000) {
  const deadline = Date.now() + timeout;
  while (Date.now() < deadline) {
    const value = await fn();
    if (value) return value;
    await Bun.sleep(40);
  }
  throw new Error(`timeout:${label}`);
}
async function connectCdp(url) {
  const socket = new WebSocket(url);
  await new Promise((resolve, reject) => {
    const timer = setTimeout(
      () => reject(new Error("cdp-open-timeout")),
      10000,
    );
    socket.addEventListener(
      "open",
      () => {
        clearTimeout(timer);
        resolve();
      },
      { once: true },
    );
    socket.addEventListener(
      "error",
      () => {
        clearTimeout(timer);
        reject(new Error("cdp-open-error"));
      },
      { once: true },
    );
  });
  sockets.push(socket);
  let nextId = 0;
  const pending = new Map();
  socket.addEventListener("message", (event) => {
    const msg = JSON.parse(String(event.data));
    if (msg.id === undefined) return;
    const item = pending.get(msg.id);
    if (!item) return;
    pending.delete(msg.id);
    if (msg.error)
      item.reject(new Error(`cdp-protocol:${msg.error.code ?? "unknown"}`));
    else item.resolve(msg.result ?? {});
  });
  socket.addEventListener("close", () => {
    for (const item of pending.values()) item.reject(new Error("cdp-closed"));
    pending.clear();
  });
  return {
    call(method, params = {}) {
      const id = ++nextId;
      return new Promise((resolve, reject) => {
        const timer = setTimeout(() => {
          pending.delete(id);
          reject(new Error(`cdp-timeout:${method}`));
        }, 15000);
        pending.set(id, {
          resolve: (value) => {
            clearTimeout(timer);
            resolve(value);
          },
          reject: (error) => {
            clearTimeout(timer);
            reject(error);
          },
        });
        socket.send(JSON.stringify({ id, method, params }));
      });
    },
  };
}
async function evaluate(cdp, expression) {
  const result = await cdp.call("Runtime.evaluate", {
    expression,
    returnByValue: true,
    awaitPromise: true,
  });
  if (result.exceptionDetails) throw new Error("renderer-exception");
  return result.result?.value;
}
async function getTargets(port) {
  const r = await fetch(`http://127.0.0.1:${port}/json/list`);
  assert.equal(r.status, 200);
  return r.json();
}
async function launch(profile, urls, position, autoSelect = false) {
  await mkdir(profile, { mode: 0o700 });
  const args = [
    chrome,
    `--user-data-dir=${profile}`,
    "--remote-debugging-port=0",
    "--remote-debugging-address=127.0.0.1",
    "--no-first-run",
    "--no-default-browser-check",
    "--disable-background-networking",
    "--disable-extensions",
    "--disable-component-update",
    "--remote-allow-origins=*",
    "--window-size=1040,704",
    `--window-position=${position},0`,
    // Expose only a documentation-range host address inside the no-route netns.
    ...(networkProfile === "none"
      ? []
      : ["--disable-features=WebRtcHideLocalIpsWithMdns"]),
    `--ignore-certificate-errors-spki-list=${tlsFixture.spkiPin}`,
    ...(typeof process.getuid === "function" && process.getuid() === 0
      ? ["--no-sandbox"]
      : []),
    ...(autoSelect
      ? [`--auto-select-tab-capture-source-by-title=${title}`]
      : []),
    ...urls,
  ];
  const child = Bun.spawn(args, {
    stdin: "ignore",
    stdout: "ignore",
    stderr: "ignore",
  });
  browsers.push(child);
  const active = join(profile, "DevToolsActivePort");
  const port = await waitFor(
    async () => {
      if (child.exitCode !== null || child.signalCode !== null)
        throw new Error("chrome-exited");
      try {
        return (await readFile(active, "utf8")).split("\n", 1)[0];
      } catch {
        return undefined;
      }
    },
    "DevToolsActivePort",
    30000,
  );
  return { child, port: Number(port) };
}
async function connectPage(port, url) {
  const target = await waitFor(
    async () =>
      (await getTargets(port)).find(
        (t) => t.type === "page" && t.url.startsWith(url),
      ),
    "target",
  );
  const cdp = await connectCdp(target.webSocketDebuggerUrl);
  await cdp.call("Page.enable");
  await cdp.call("Runtime.enable");
  return cdp;
}
async function click(cdp, selector) {
  await cdp.call("Page.bringToFront");
  const point = await evaluate(
    cdp,
    `(()=>{const e=document.querySelector(${JSON.stringify(selector)});if(!e)return null;const r=e.getBoundingClientRect();return {x:r.left+r.width/2,y:r.top+r.height/2,ok:r.width>0&&r.height>0}})()`,
  );
  assert(point?.ok, `not-visible:${selector}`);
  await cdp.call("Input.dispatchMouseEvent", {
    type: "mouseMoved",
    x: point.x,
    y: point.y,
  });
  await cdp.call("Input.dispatchMouseEvent", {
    type: "mousePressed",
    x: point.x,
    y: point.y,
    button: "left",
    clickCount: 1,
  });
  await cdp.call("Input.dispatchMouseEvent", {
    type: "mouseReleased",
    x: point.x,
    y: point.y,
    button: "left",
    clickCount: 1,
  });
}
function percentile(values, p) {
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.max(0, Math.ceil(p * sorted.length) - 1)];
}

server = Bun.serve({
  hostname: "127.0.0.1",
  port: fixturePort,
  tls: {
    key: await readFile(tlsFixture.key),
    cert: await readFile(tlsFixture.cert),
  },
  fetch(request, instance) {
    const url = new URL(request.url);
    if (url.pathname === "/signal" || url.pathname === "/video") {
      const role = url.searchParams.get("role"),
        valid = role === "sender" || role === "receiver";
      if (
        !valid ||
        !instance.upgrade(request, { data: { role, channel: url.pathname } })
      )
        return new Response("socket unavailable", { status: 400 });
      return undefined;
    }
    if (["/source", "/controller", "/receiver"].includes(url.pathname)) {
      const kind =
        url.pathname === "/receiver" ? "video" : url.pathname.slice(1);
      return new Response(htmlFor(kind), {
        headers: {
          "content-type": "text/html; charset=utf-8",
          "cache-control": "no-store",
        },
      });
    }
    return new Response("not found", { status: 404 });
  },
  websocket: {
    open(ws) {
      const key = `${ws.data.channel}:${ws.data.role}`;
      peers.set(key, ws);
      peerReady.set(key, true);
    },
    message(ws, message) {
      const channel = ws.data.channel,
        role = ws.data.role;
      const otherRole = role === "sender" ? "receiver" : "sender";
      if (channel === "/video") {
        if (typeof message === "string")
          videoSocketPayloadBytes.text += new TextEncoder().encode(
            message,
          ).byteLength;
        else
          videoSocketPayloadBytes.binary +=
            message?.byteLength ?? message?.length ?? 0;
      }
      const other = peers.get(`${channel}:${otherRole}`);
      if (other?.readyState === WebSocket.OPEN) other.send(message);
    },
    close(ws) {
      const key = `${ws.data.channel}:${ws.data.role}`;
      if (peers.get(key) === ws) {
        peers.delete(key);
        peerReady.set(key, false);
      }
    },
  },
});
try {
  const origin = server.url.href.replace(/\/$/, "");
  const urls = {
    source: `${origin}/source?run=${runId}`,
    controller: `${origin}/controller?run=${runId}`,
    receiver: `${origin}/receiver?run=${runId}`,
  };
  const sender = await launch(
    join(scratch, "sender-profile"),
    [urls.controller, urls.source],
    0,
    true,
  );
  const receiver = await launch(
    join(scratch, "receiver-profile"),
    [urls.receiver],
    1080,
  );
  const controller = await connectPage(sender.port, urls.controller),
    source = await connectPage(sender.port, urls.source);
  const rtc = await connectPage(receiver.port, urls.receiver);
  await source.call("Emulation.setDeviceMetricsOverride", {
    width: 800,
    height: 600,
    deviceScaleFactor: 1,
    mobile: false,
  });
  await waitFor(
    () =>
      [
        "/signal:sender",
        "/signal:receiver",
        "/video:sender",
        "/video:receiver",
      ].every((k) => peerReady.get(k)),
    "secure signaling and encoded-video sockets",
  );
  await click(controller, "#start");
  const start = await waitFor(
    () =>
      evaluate(
        controller,
        "window.offerSent||window.startError?{error:window.startError||null,trusted:window.startTrusted,settings:window.captureSettings}:null",
      ),
    "trusted capture start",
    30000,
  );
  assert.equal(start.error, null, `capture-error:${start.error}`);
  assert.equal(start.trusted, true);
  assert.equal(start.settings.displaySurface, "browser");
  await source.call("Page.bringToFront");
  let rtcInitial;
  try {
    rtcInitial = await waitFor(
      async () => {
        const s = await evaluate(
          rtc,
          "({ice:window.receiverState.iceState,w:window.receiverState.videoWidth,h:window.receiverState.videoHeight,initial:window.receiverState.initialColor,error:window.receiverState.error})",
        );
        return s.error ||
          ((s.ice === "connected" || s.ice === "completed") &&
            s.w > 0 &&
            s.h > 0 &&
            s.initial === palette[0])
          ? s
          : undefined;
      },
      "RTC initial frame",
      30000,
    );
  } catch (error) {
    const diagnostics = await Promise.all([
      evaluate(rtc, "(async()=>({state:window.receiverState,rtc:await window.diagnoseRtc()}))()"),
      evaluate(controller, "({startError:window.startError,connection:window.connectionDiagnostics?.()})"),
    ]);
    throw new Error(`${error.message}:${JSON.stringify(diagnostics)}`);
  }
  assert.equal(rtcInitial.error, "", "rtc-initial-state-error");
  await waitFor(
    async () => {
      const s = await evaluate(rtc, "window.wssState");
      return s?.framesDecoded > 0 && s.initialColor === palette[0]
        ? s
        : undefined;
    },
    "secure WebCodecs initial frame",
    30000,
  );
  if (networkProfile !== "none") {
    networkStart = {
      loopback: readLoopbackCounters(),
      cpuPsi: await readFile("/proc/pressure/cpu", "utf8"),
    };
    if (networkProfile === "per-transport-netem") {
      assert(server.port > 0);
      qdiscStart = startMediaNetem(server.port);
    }
  }
  const webrtcMs = [],
    wssMs = [];
  const started = Date.now();
  for (let id = 1; id <= clickCount; id++) {
    await click(source, "#advance");
    const proof = await waitFor(
      () =>
        evaluate(
          source,
          `window.clickProof.length>=${id}?window.clickProof[${id - 1}]:null`,
        ),
      `trusted click ${id}`,
      10000,
    );
    assert.equal(proof.id, id);
    assert.equal(proof.trusted, true);
    const [rtcState, wssState] = await Promise.all([
      waitFor(
        async () => {
          const s = await evaluate(rtc, "window.receiverState");
          return s?.transitions?.length >= id || s?.error ? s : undefined;
        },
        `RTC decoded transition ${id}`,
        15000,
      ),
      waitFor(
        async () => {
          const s = await evaluate(rtc, "window.wssState");
          return s?.transitions?.length >= id || s?.error ? s : undefined;
        },
        `WSS decoded transition ${id}`,
        15000,
      ).catch(async (error) => {
        const diag = await evaluate(
          rtc,
          "({wss:window.wssState,sender:window.videoStats})",
        );
        throw new Error(`${error.message}:${JSON.stringify(diag)}`);
      }),
    ]);
    assert.equal(
      rtcState.transitions.length >= id,
      true,
      `rtc-transition-not-observed:${id}:${rtcState.error}`,
    );
    assert.equal(
      wssState.transitions.length >= id,
      true,
      `wss-transition-not-observed:${id}:${wssState.error}`,
    );
    const r = rtcState.transitions[id - 1],
      w = wssState.transitions[id - 1];
    for (const [name, item] of [
      ["rtc", r],
      ["wss-video", w],
    ]) {
      assert.equal(item.id, id);
      assert.equal(item.color, proof.color);
      assert.equal(item.trusted, true);
      assert(
        item.latencyMs >= 0 && item.latencyMs < 15000,
        `bad ${name} latency`,
      );
    }
    webrtcMs.push(r.latencyMs);
    wssMs.push(w.latencyMs);
  }
  const pngBefore = await source.call("Page.captureScreenshot", {
    format: "png",
    captureBeyondViewport: false,
  });
  const beforeBytes = Buffer.from(pngBefore.data, "base64");
  assert.equal(beforeBytes.toString("ascii", 1, 4), "PNG");
  assert.deepEqual(
    {
      width: beforeBytes.readUInt32BE(16),
      height: beforeBytes.readUInt32BE(20),
    },
    { width: 800, height: 600 },
    "Source screenshot viewport drifted",
  );
  await source.call("Input.dispatchMouseEvent", {
    type: "mouseMoved",
    x: 160,
    y: 515,
  });
  await source.call("Input.dispatchMouseEvent", {
    type: "mouseWheel",
    x: 160,
    y: 515,
    deltaX: 0,
    deltaY: 132,
  });
  const scrollProof = await waitFor(
    () => evaluate(source, "window.scrollProof?.top>0?window.scrollProof:null"),
    "trusted fixture scroll",
    10000,
  );
  assert.equal(scrollProof.trusted, true);
  assert(scrollProof.top > 0);
  const pngAfter = await source.call("Page.captureScreenshot", {
    format: "png",
    captureBeyondViewport: false,
  });
  const afterBytes = Buffer.from(pngAfter.data, "base64");
  assert.deepEqual(
    { width: afterBytes.readUInt32BE(16), height: afterBytes.readUInt32BE(20) },
    { width: 800, height: 600 },
    "Scrolled fixture screenshot dimensions changed",
  );
  const referenceSetup = await evaluate(
    rtc,
    `window.setReferences(${JSON.stringify(pngBefore.data)},${JSON.stringify(pngAfter.data)})`,
  );
  assert.deepEqual(referenceSetup, { width: 800, height: 600 });
  let scrollQuality;
  try {
    scrollQuality = await waitFor(
      async () => {
        const result = await evaluate(rtc, "window.measureScroll()");
        return result.referenceDelta > 2 &&
          result.webrtcAfter < 6 &&
          result.webrtcAfter < result.webrtcBefore &&
          result.wssAfter < 6 &&
          result.wssAfter < result.wssBefore
          ? result
          : undefined;
      },
      "both decoded paths show trusted scrolling",
      30000,
    );
  } catch (error) {
    const [scrollState, rtcState, wssState, senderState] = await Promise.all([
      evaluate(rtc, "window.measureScroll()"),
      evaluate(rtc, "window.receiverState"),
      evaluate(rtc, "window.wssState"),
      evaluate(controller, "({videoStats:window.videoStats,connection:window.connectionDiagnostics?.()})"),
    ]);
    const diagnostic = {
      status: "scroll-convergence-failed",
      error: error.message,
      clickMeasurements: {
        webrtcMs,
        wssMs,
        webrtcP50: percentile(webrtcMs, 0.5),
        webrtcP95: percentile(webrtcMs, 0.95),
        wssP50: percentile(wssMs, 0.5),
        wssP95: percentile(wssMs, 0.95),
      },
      scrollState,
      rtcState,
      wssState,
      senderState,
      loopback: networkStart ? {
        before: networkStart.loopback,
        after: readLoopbackCounters(),
        cpuPsiStart: networkStart.cpuPsi,
        cpuPsiEnd: await readFile("/proc/pressure/cpu", "utf8"),
      } : null,
      qdisc: mediaNetemApplied ? readQdiscCounters() : null,
      qdiscStart,
    };
    await writeFile(
      join(tempRoot, "network-failure-diagnostic.json"),
      JSON.stringify(diagnostic, null, 2),
      { mode: 0o600 },
    );
    throw new Error(`${error.message}:${JSON.stringify({ scrollState, counters: diagnostic.qdisc })}`);
  }
  const textQuality = await evaluate(rtc, "window.measureText()");
  assert(textQuality.font12.referenceGlyphPixels > 0);
  assert(textQuality.font16.referenceGlyphPixels > 0);
  const [rtcStats, senderRtp, wssSenderStats, wssReceiverStats] =
    await Promise.all([
      evaluate(rtc, "window.collectStats()"),
      evaluate(controller, "window.senderStats()"),
      evaluate(controller, "window.videoStats"),
      evaluate(rtc, "window.wssState"),
    ]);
  if (networkProfile !== "none") {
    assert.equal(rtcStats.selectedCandidatePair?.localProtocol, "udp");
    assert.equal(rtcStats.selectedCandidatePair?.remoteProtocol, "udp");
  }
  const webrtcCandidateRoutes = networkProfile === "none"
    ? null
    : [
        rtcStats.selectedCandidatePair?.localAddress,
        rtcStats.selectedCandidatePair?.remoteAddress,
      ].map(verifyCandidateRoute);
  if (networkProfile !== "none") {
    const loopbackEnd = readLoopbackCounters();
    const cpuPsiEnd = await readFile("/proc/pressure/cpu", "utf8");
    const qdiscs = mediaNetemApplied ? readQdiscCounters() : null;
    if (mediaNetemApplied) {
      const webrtcUdp = qdiscs.find((item) => item.handle === "10:");
      const wssTcp = qdiscs.find((item) => item.handle === "20:");
      assert(webrtcUdp?.bytes > 0 && webrtcUdp?.packets > 0);
      assert(wssTcp?.bytes > 0 && wssTcp?.packets > 0);
      networkMetrics = {
        profile: networkProfile,
        namespace: networkNamespace,
        webrtcCandidateRoutes,
        endpoints: { wss: `127.0.0.1:${server.port}`, webrtc: "selected ICE UDP pair" },
        filters: {
          webrtc: "IPv4+IPv6 UDP -> netem qdisc 10:",
          wss: `IPv4+IPv6 TCP src/dst port ${server.port} -> netem qdisc 20:`,
          other: "default loopback band; unshaped (includes CDP)",
        },
        shaping: { rateKbitPerSecond: 1024, delayMs: 50, randomLossPercent: 0.5 },
        counters: {
          webrtcUdp: webrtcUdp && {
            bytes: webrtcUdp.bytes,
            packets: webrtcUdp.packets,
            drops: webrtcUdp.drops,
          },
          wssTcp: wssTcp && {
            bytes: wssTcp.bytes,
            packets: wssTcp.packets,
            drops: wssTcp.drops,
          },
          before: qdiscStart?.map((qdisc) => ({
            kind: qdisc.kind,
            handle: qdisc.handle,
            bytes: qdisc.bytes,
            packets: qdisc.packets,
            drops: qdisc.drops,
          })),
        },
        loopback: {
          before: networkStart.loopback,
          after: loopbackEnd,
          cpuPsiStart: networkStart.cpuPsi,
          cpuPsiEnd,
        },
        simultaneousSharedBottleneck: false,
      };
      stopMediaNetem();
    } else {
      networkMetrics = {
        profile: networkProfile,
        namespace: networkNamespace,
        webrtcCandidateRoutes,
        endpoints: { wss: `127.0.0.1:${server.port}`, webrtc: "selected ICE UDP pair" },
        shaping: null,
        loopback: {
          before: networkStart.loopback,
          after: loopbackEnd,
          cpuPsiStart: networkStart.cpuPsi,
          cpuPsiEnd,
        },
      };
    }
  }
  const elapsed = Date.now() - started;
  assert.equal(rtcStats.iceState, "connected");
  assert.equal(senderRtp.trackSettings.displaySurface, "browser");
  assert.deepEqual(
    {
      width: senderRtp.trackSettings.width,
      height: senderRtp.trackSettings.height,
    },
    { width: 800, height: 600 },
  );
  assert.deepEqual(
    { width: rtcStats.inbound.width, height: rtcStats.inbound.height },
    { width: 800, height: 600 },
  );
  assert.equal(rtcStats.candidateTypes.local, "host");
  assert.equal(rtcStats.candidateTypes.remote, "host");
  assert.equal(wssSenderStats.errors.length, 0);
  assert.equal(wssReceiverStats.transitions.length, clickCount);
  assert.equal(wssReceiverStats.decodeErrors, 0);
  const output = {
    status: "pass",
    scope: "isolated diagnostic; no product transport or grants",
    browserVersion,
    chromeSha256: chromeSha,
    fixture: {
      captureTitle: title,
      viewport: {
        width: rtcStats.inbound.width,
        height: rtcStats.inbound.height,
      },
      trustedClicks: clickCount,
      localTls: true,
      certificatePin: "ephemeral SPKI pin scoped to test Chrome",
      signalingOrigin: "127.0.0.1",
      iceServers: 0,
      nominatedCandidateTypes: rtcStats.candidateTypes,
      selectedCandidatePair: rtcStats.selectedCandidatePair,
      trustedScroll: { top: scrollProof.top },
    },
    network: networkMetrics,
    webrtc: {
      codec: rtcStats.codec,
      senderEncoding: { maxBitrate: 1000000, maxFramerate: 30 },
      encodedFrames: senderRtp.outbound?.framesEncoded,
      encodedBytes: senderRtp.outbound?.bytesSent,
      decodedFrames: rtcStats.inbound.framesDecoded,
      receivedBytes: rtcStats.inbound.bytesReceived,
      latencyMs: {
        samples: webrtcMs,
        p50: percentile(webrtcMs, 0.5),
        p95: percentile(webrtcMs, 0.95),
      },
    },
    wssVideo: {
      encoding: "VP8 WebCodecs VideoEncoder/VideoDecoder",
      codec: wssReceiverStats.codec,
      encodedChunks: wssSenderStats.chunks,
      encodedBytes: wssSenderStats.bytes,
      applicationPayloadBytes:
        videoSocketPayloadBytes.binary + videoSocketPayloadBytes.text,
      binaryChunkBytes: videoSocketPayloadBytes.binary,
      controlTextBytes: videoSocketPayloadBytes.text,
      decodedFrames: wssReceiverStats.framesDecoded,
      sourceFrameSize: wssSenderStats.inputFrameSize,
      encodedResolution: wssSenderStats.encodedSize,
      receivedVideoBytes: wssReceiverStats.bytesReceived,
      skippedForBackpressure: wssSenderStats.skippedForBackpressure,
      skippedDecoderQueue: wssReceiverStats.skippedFrames,
      latencyMs: {
        samples: wssMs,
        p50: percentile(wssMs, 0.5),
        p95: percentile(wssMs, 0.95),
      },
    },
    perceptualChecks: {
      textThreshold:
        "mean RGB <180; black-pixel precision/recall against source screenshot; not OCR",
      textQuality,
      scrollQuality,
    },
    sequenceElapsedMs: elapsed,
    productIntegration: false,
    comparisonLimit:
      "single host, one 24-click interaction sequence per process; the optional private profile shapes WebRTC UDP and fixture-server TCP on separate equal queues after startup; CDP stays unshaped, so this is not a shared-link capacity test",
  };
  console.log(JSON.stringify(output));
} finally {
  stopMediaNetem();
  for (const socket of sockets) socket.close();
  for (const child of browsers)
    if (child.exitCode === null && child.signalCode === null)
      child.kill("SIGTERM");
  await Promise.all(browsers.map((child) => child.exited));
  server?.stop(true);
  if (!keepArtifacts) await rm(scratch, { recursive: true, force: true });
  else console.log(JSON.stringify({ artifacts: scratch }));
}
