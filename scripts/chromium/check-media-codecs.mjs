#!/usr/bin/env node
// Checks that a built CloudChromium plays H.264 and AAC (the proprietary_codecs=true,
// ffmpeg_branding="Chrome" build), through the DevTools protocol.
//
//   node scripts/chromium/check-media-codecs.mjs CHROME_BINARY [--video FILE.mp4] [--expect-absent]
//
// 1. canPlayType / MediaSource.isTypeSupported / MediaCapabilities for avc1 + mp4a (and, as a control,
//    VP9 and Opus, which every build plays).
// 2. If --video is given (an H.264 + AAC mp4, for example made with
//    `ffmpeg -f lavfi -i testsrc=d=2 -f lavfi -i sine=d=2 -c:v libx264 -pix_fmt yuv420p -c:a aac x.mp4`):
//    serves it over http on 127.0.0.1, plays it in a <video>, and requires that video frames were decoded,
//    the playback position advanced, the duration is right, there was no error and (when the engine
//    reports it) audio bytes were decoded.
// --expect-absent inverts check 1 and 2 (a Chromium-branded build must NOT play them): used to prove the
// check can fail.
//
// Exit code 0: all required checks passed. The user data directory is a fresh temporary one.

import { spawn } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, existsSync } from 'node:fs';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const args = process.argv.slice(2);
const binary = args.find((a) => !a.startsWith('--') && args[args.indexOf(a) - 1] !== '--video');
const videoIdx = args.indexOf('--video');
const video = videoIdx >= 0 ? args[videoIdx + 1] : null;
const expectAbsent = args.includes('--expect-absent');
if (!binary) {
  console.error('usage: check-media-codecs.mjs CHROME_BINARY [--video FILE.mp4] [--expect-absent]');
  process.exit(2);
}

const failures = [];
const check = (name, ok, detail = '') => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${name}${detail ? ' : ' + detail : ''}`);
  if (!ok) failures.push(name);
};

const userDir = mkdtempSync(join(tmpdir(), 'cc-media-'));
const chrome = spawn(binary, [
  '--headless=new', '--no-sandbox', '--disable-gpu', `--user-data-dir=${userDir}`,
  '--remote-debugging-port=0', '--no-first-run', '--no-default-browser-check',
  '--autoplay-policy=no-user-gesture-required', 'about:blank',
], { stdio: ['ignore', 'ignore', 'pipe'] });
let stderr = '';
chrome.stderr.on('data', (d) => { stderr += d; });

let server = null;
const cleanup = () => {
  try { chrome.kill('SIGTERM'); } catch {}
  try { server?.close(); } catch {}
  setTimeout(() => { try { rmSync(userDir, { recursive: true, force: true }); } catch {} }, 1500);
};

async function waitFor(fn, ms, what) {
  const end = Date.now() + ms;
  for (;;) {
    const v = await fn();
    if (v) return v;
    if (Date.now() > end) throw new Error('timeout waiting for ' + what);
    await new Promise((r) => setTimeout(r, 200));
  }
}

try {
  const portFile = join(userDir, 'DevToolsActivePort');
  await waitFor(() => existsSync(portFile), 30000, 'DevToolsActivePort');
  await waitFor(() => readFileSync(portFile, 'utf8').split('\n').length >= 2, 5000, 'port file content');
  const [port] = readFileSync(portFile, 'utf8').split('\n');
  const targets = await waitFor(async () => {
    try {
      const t = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json();
      return t.find((x) => x.type === 'page');
    } catch { return null; }
  }, 30000, 'page target');
  const ws = new WebSocket(targets.webSocketDebuggerUrl);
  await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
  let nextId = 1;
  const pending = new Map();
  ws.onmessage = (m) => {
    const msg = JSON.parse(m.data);
    if (msg.id && pending.has(msg.id)) { pending.get(msg.id)(msg); pending.delete(msg.id); }
  };
  const send = (method, params = {}) => new Promise((res) => {
    const id = nextId++;
    pending.set(id, res);
    ws.send(JSON.stringify({ id, method, params }));
  });
  const evaluate = async (expression) => {
    const r = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true });
    if (r.result?.exceptionDetails) throw new Error(JSON.stringify(r.result.exceptionDetails));
    return r.result.result.value;
  };

  const version = await waitFor(async () => {
    try { return (await (await fetch(`http://127.0.0.1:${port}/json/version`)).json()).Browser; } catch { return null; }
  }, 30000, 'json/version');
  console.log('browser', version);

  // 1. Capability queries.
  const caps = await evaluate(`(async () => {
    const v = document.createElement('video');
    const a = document.createElement('audio');
    const out = {
      canPlayH264AAC: v.canPlayType('video/mp4; codecs="avc1.42E01E, mp4a.40.2"'),
      canPlayH264High: v.canPlayType('video/mp4; codecs="avc1.640028"'),
      canPlayMp4: v.canPlayType('video/mp4'),
      canPlayAAC: a.canPlayType('audio/mp4; codecs="mp4a.40.2"'),
      canPlayAacAdts: a.canPlayType('audio/aac'),
      canPlayVP9: v.canPlayType('video/webm; codecs="vp9"'),
      canPlayOpus: a.canPlayType('audio/ogg; codecs="opus"'),
      msH264AAC: MediaSource.isTypeSupported('video/mp4; codecs="avc1.42E01E, mp4a.40.2"'),
      msVP9: MediaSource.isTypeSupported('video/webm; codecs="vp9"'),
    };
    try {
      const r = await navigator.mediaCapabilities.decodingInfo({
        type: 'file',
        video: { contentType: 'video/mp4; codecs="avc1.42E01E"', width: 640, height: 360, bitrate: 1e6, framerate: 30 },
        audio: { contentType: 'audio/mp4; codecs="mp4a.40.2"', channels: '2', bitrate: 128000, samplerate: 44100 },
      });
      out.mediaCapabilitiesSupported = r.supported;
    } catch (e) { out.mediaCapabilitiesSupported = 'error: ' + e; }
    return out;
  })()`);
  console.log(JSON.stringify(caps));
  const want = !expectAbsent;
  const yes = (s) => s === 'probably' || s === 'maybe';
  check('canPlayType video/mp4 avc1+mp4a', yes(caps.canPlayH264AAC) === want, caps.canPlayH264AAC);
  check('canPlayType video/mp4 avc1 High', yes(caps.canPlayH264High) === want, caps.canPlayH264High);
  check('canPlayType audio/mp4 mp4a.40.2', yes(caps.canPlayAAC) === want, caps.canPlayAAC);
  check('MediaSource.isTypeSupported avc1+mp4a', caps.msH264AAC === want, String(caps.msH264AAC));
  check('MediaCapabilities decodingInfo avc1+mp4a', caps.mediaCapabilitiesSupported === want, String(caps.mediaCapabilitiesSupported));
  check('control: VP9 plays', yes(caps.canPlayVP9), caps.canPlayVP9);
  check('control: Opus plays', yes(caps.canPlayOpus), caps.canPlayOpus);

  // 2. Real playback.
  if (video) {
    const bytes = readFileSync(video);
    server = createServer((req, res) => {
      if (req.url.startsWith('/v.mp4')) {
        const range = req.headers.range;
        if (range) {
          const m = /bytes=(\d*)-(\d*)/.exec(range);
          const start = m[1] ? Number(m[1]) : 0;
          const end = m[2] ? Number(m[2]) : bytes.length - 1;
          res.writeHead(206, {
            'Content-Type': 'video/mp4', 'Accept-Ranges': 'bytes',
            'Content-Range': `bytes ${start}-${end}/${bytes.length}`, 'Content-Length': end - start + 1,
          });
          res.end(bytes.subarray(start, end + 1));
        } else {
          res.writeHead(200, { 'Content-Type': 'video/mp4', 'Accept-Ranges': 'bytes', 'Content-Length': bytes.length });
          res.end(bytes);
        }
      } else {
        res.writeHead(200, { 'Content-Type': 'text/html' });
        res.end('<!doctype html><title>media</title><body>ok');
      }
    });
    await new Promise((r) => server.listen(0, '127.0.0.1', r));
    const origin = `http://127.0.0.1:${server.address().port}`;
    await send('Page.enable');
    await send('Page.navigate', { url: origin + '/' });
    await waitFor(async () => (await evaluate('location.href')).startsWith(origin), 15000, 'navigation');
    const played = await evaluate(`(async () => {
      const v = document.createElement('video');
      v.muted = false; v.src = '/v.mp4?x=' + Date.now(); v.playsInline = true;
      document.body.appendChild(v);
      const result = { error: null };
      const done = new Promise((resolve) => {
        v.onended = () => resolve('ended');
        v.onerror = () => { result.error = v.error && (v.error.code + ' ' + v.error.message); resolve('error'); };
        setTimeout(() => resolve('timeout'), 20000);
      });
      try { await v.play(); } catch (e) { result.error = 'play(): ' + e; }
      const state = await done;
      const q = v.getVideoPlaybackQuality ? v.getVideoPlaybackQuality() : {};
      return Object.assign(result, {
        state, duration: v.duration, currentTime: v.currentTime, width: v.videoWidth, height: v.videoHeight,
        decodedFrames: q.totalVideoFrames, droppedFrames: q.droppedVideoFrames,
        audioBytes: v.webkitAudioDecodedByteCount, videoBytes: v.webkitVideoDecodedByteCount,
        audioTracks: v.audioTracks ? v.audioTracks.length : null,
      });
    })()`);
    console.log(JSON.stringify(played));
    if (want) {
      check('playback ended without error', played.state === 'ended' && !played.error, `${played.state} ${played.error ?? ''}`);
      check('duration is about 2 s', played.duration > 1.5 && played.duration < 2.6, String(played.duration));
      check('position reached the end', played.currentTime > 1.5, String(played.currentTime));
      check('video size 320x240', played.width === 320 && played.height === 240, `${played.width}x${played.height}`);
      check('video frames decoded', played.decodedFrames > 20, String(played.decodedFrames));
      check('video bytes decoded', played.videoBytes === undefined || played.videoBytes > 0, String(played.videoBytes));
      check('audio bytes decoded', played.audioBytes === undefined || played.audioBytes > 0, String(played.audioBytes));
    } else {
      check('playback fails in a build without proprietary codecs', played.state === 'error' || played.error, `${played.state} ${played.error ?? ''}`);
    }
  }
  ws.close();
} catch (e) {
  check('script ran', false, String(e && e.stack || e));
  console.error(stderr.slice(-2000));
} finally {
  cleanup();
}
if (failures.length) {
  console.log(`\n${failures.length} check(s) failed`);
  process.exit(1);
}
console.log('\nall media codec checks passed');
setTimeout(() => process.exit(0), 100);
