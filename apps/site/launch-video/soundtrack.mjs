// node soundtrack.mjs out.wav: original music and effects for reel.js, synthesised from scratch
// (no samples, so nothing to license). 96 BPM, D major, one bar = 2.5 s. Times are reel.js seconds.
import { writeFileSync } from 'node:fs';
const SR = 48000, DUR = 42, N = SR * DUR, BAR = 2.5, BEAT = BAR / 4, TAU = Math.PI * 2;
const bus = () => [new Float32Array(N), new Float32Array(N)];
const music = bus(), drums = bus(), fx = bus(), send = bus();
let seed = 7; const rnd = () => ((seed = (seed * 16807) % 2147483647) / 2147483647) * 2 - 1;
const hz = m => 440 * 2 ** ((m - 69) / 12);
// add a mono voice f(seconds since start) to a bus, panned -1..1, with some sent to the reverb
function put(b, at, len, pan, wet, f) {
  const s0 = Math.round(at * SR), l = Math.cos((pan + 1) * Math.PI / 4), r = Math.sin((pan + 1) * Math.PI / 4);
  for (let i = Math.max(0, -s0), n = Math.min(len * SR, N - s0); i < n; i++) { const v = f(i / SR), k = s0 + i; b[0][k] += v * l; b[1][k] += v * r; send[0][k] += v * l * wet; send[1][k] += v * r * wet; }
}
const edge = (t, len, a, r) => Math.min(1, t / a, (len - t) / r);

/* ---------- voices ---------- */
const pluck = (at, m, g, pan = 0, b = music) => { const f = hz(m); g *= 1.25; put(b, at, 1.4, pan, .35, t => g * Math.min(1, t / .003) * (Math.sin(TAU * f * t) * Math.exp(-t * 5) + .3 * Math.sin(TAU * f * 4 * t) * Math.exp(-t * 16) + .08 * Math.sin(TAU * f * 9.2 * t) * Math.exp(-t * 40))); };
const bell = (at, m, g, pan = 0, b = music) => { const f = hz(m); g *= 1.15; put(b, at, 2.6, pan, .6, t => g * Math.min(1, t / .004) * Math.exp(-t * 2.2) * Math.sin(TAU * f * t + .9 * Math.exp(-t * 5) * Math.sin(TAU * f * 3 * t))); };
const bass = (at, m, len, g) => { const f = hz(m); put(music, at, len, 0, .02, t => .5 * g * edge(t, len, .012, .09) * (Math.sin(TAU * f * t) + .35 * Math.sin(TAU * 2 * f * t) + .1 * Math.sin(TAU * 3 * f * t)) * (.75 + .25 * Math.exp(-t * 6))); };
function pad(at, notes, len, g, bright = 1) {
  notes.forEach((m, n) => [-1, 1].forEach(side => { const f = hz(m) * (1 + side * .0022), ph = (n * .37 + side * .2 + 1) % 1; let a = 0, b = 0;
    put(music, at, len, side * .7, .4, t => { const x = ((f * t + ph) % 1) * 2 - 1, c = (.035 + .025 * Math.sin(t * .9 + n)) * bright; a += (x - a) * c; b += (a - b) * c; return g * b * edge(t, len, .7, .8); }); }));
}
const kick = (at, g) => put(drums, at, .4, 0, .03, t => g * Math.min(1, t / .002) * Math.exp(-t * 11) * Math.sin(TAU * (48 * t + 3.2 * (1 - Math.exp(-t * 26)))));
const noise = (b, at, len, pan, wet, lo, hi, env) => { let a = 0, c = 0; put(b, at, len, pan, wet, t => { const p = t / len, x = rnd(), kl = typeof lo === 'function' ? lo(p) : lo, kh = typeof hi === 'function' ? hi(p) : hi; a += (x - a) * kh; c += (a - c) * kl; return (a - c) * env(t, p); }); };
const snap = (at, g) => noise(drums, at, .16, .12, .3, .12, .38, t => g * Math.min(1, t / .002) * Math.exp(-t * 32));
const shake = (at, g, pan) => noise(drums, at, .07, pan, .08, .6, .95, t => g * Math.min(1, t / .008) * Math.exp(-t * 55));
/* effects */
const whoosh = (at, len, g, from = -.6, to = .6) => [0, 1].forEach(s => noise(fx, at, len, s ? to : from, .3, p => .01 + .05 * Math.sin(Math.PI * p), p => .03 + .2 * Math.sin(Math.PI * p), (t, p) => g * Math.sin(Math.PI * p) ** 2 * (s ? p : 1 - p) * 2));
const click = (at, g = .3) => { noise(fx, at, .03, 0, .1, .2, .7, t => g * Math.exp(-t * 260)); put(fx, at, .06, 0, .1, t => g * .6 * Math.exp(-t * 90) * Math.sin(TAU * 1500 * t)); };
const key = at => { click(at, .32); put(fx, at, .14, 0, .12, t => .34 * Math.min(1, t / .002) * Math.exp(-t * 34) * Math.sin(TAU * 170 * t)); };
const pop = (at, m, g = .22) => { const f = hz(m); put(fx, at, .25, 0, .3, t => g * Math.min(1, t / .003) * Math.exp(-t * 18) * Math.sin(TAU * f * (t + .012 * (1 - Math.exp(-t * 60))))); };

/* ---------- score ---------- */
const D = [38, [62, 66, 69, 76]], Bm = [35, [62, 66, 69, 74]], G = [31, [59, 62, 66, 74]], A = [33, [61, 64, 69, 74]], DF = [42 - 12, [62, 66, 69, 76]];
const bars = [D, G, D, Bm, G, DF, G, A, D, Bm, G, A, D, Bm, G, D, D];
bars.forEach(([root, ch], i) => {
  const at = i * BAR, night = i === 13 || i === 14, end = i >= 15, groove = i >= 2 && !night && !end;
  if (i < 16) pad(at - .15, ch, (end ? 4.6 : BAR + .7), i < 2 ? .15 : night ? .17 : .12, night ? .7 : i < 1 ? .6 : 1);
  if (i === 1) bass(at, root + 12, 2.3, .2);
  if (groove) { bass(at, root < 34 ? root + 12 : root, BEAT * 1.4, .27); bass(at + BEAT * 1.5, root < 34 ? root + 12 : root, BEAT * .45, .2); bass(at + BEAT * 2.5, (root < 34 ? root + 12 : root) + (i % 2 ? 0 : 7), BEAT * 1.2, .22); }
  if (night) bass(at, root + 12, 2.4, .18);
  // plucked pattern: sparse at first, eighths in the groove
  const pat = i < 2 ? [0, , , 2, , , 3, ,] : night ? [0, , 2, , 3, , 1, ,] : end ? [] : [0, 2, 1, 3, 2, 0, 3, 1];
  pat.forEach((n, k) => pluck(at + k * BEAT / 2 + (k % 2 ? .012 : 0), ch[n] + (night ? 12 : 0), (k % 4 ? .12 : .17) * (night ? .55 : 1), k % 2 ? .35 : -.35));
  if (groove && i !== 7) { kick(at, .5); kick(at + BEAT * 2, .44); if (i % 4 === 1) kick(at + BEAT * 3.5, .28); if (i > 2) { snap(at + BEAT, .5); snap(at + BEAT * 3, .5); } for (let k = 0; k < 8; k++) shake(at + k * BEAT / 2, k % 2 ? .26 : .13, k % 2 ? .4 : -.3); }
});
// melody [bar, eighth, note]
[[1, 4, 78], [1, 6, 81], [3, 0, 81], [3, 3, 78], [4, 0, 79], [4, 5, 78], [5, 0, 81], [5, 3, 83], [5, 6, 81], [6, 0, 78], [6, 4, 74], [8, 0, 78], [8, 3, 81], [9, 0, 86], [9, 4, 85], [9, 6, 81], [11, 0, 81], [11, 4, 76], [13, 1, 86], [13, 5, 81], [14, 1, 83], [14, 5, 78]].forEach(([b, k, m]) => bell(b * BAR + k * BEAT / 2, m, b >= 13 ? .12 : .1, b % 2 ? .25 : -.2));
// ending: everything lands on D
kick(37.5, .6); bass(37.5, 38, 3.4, .3); [62, 69, 74, 78, 81, 86].forEach((m, i) => bell(37.5 + i * .09, m, .13, (i % 2 ? 1 : -1) * .3)); [74, 78, 81].forEach((m, i) => bell(38.9 + i * .14, m, .07, .2));

/* ---------- effects, on the picture ---------- */
whoosh(1.9, 1.1, .5); [2.75, 2.85, 2.95, 3.05].forEach((t, i) => pop(t, [74, 78, 81, 86][i], .13));
whoosh(4.35, 1.1, .42, .6, -.6);
click(7.65); whoosh(7.7, .95, .5); whoosh(9.3, 1, .22);
click(12.7); whoosh(13.15, 1.4, .3, -.7, .7); pop(14.58, 81, .24);
[18.1, 18.95, 19.8].forEach(t => { key(t); whoosh(t + .02, .6, .3, .7, -.4); });
for (let t = 20.95, i = 0; t < 26.4; t += .083 + .04 * Math.abs(rnd()), i++) if (i % 7 !== 6) click(t, .022); // typing
pop(21.72, 74, .1); whoosh(22.8, 1, .25, .7, -.2); whoosh(25.55, .8, .2, -.2, .7);
bell(26.12, 81, .2, 0, fx); bell(26.27, 86, .2, 0, fx); // Agent needs you
click(27.65); whoosh(27.7, .9, .45); click(30.65); bell(30.72, 86, .13, 0, fx); bell(30.86, 90, .13, 0, fx);
whoosh(31.75, 1.2, .45); whoosh(33.2, 1.2, .16, .8, .2);
[0, 1, 2, 3, 4, 5].forEach(i => { pop(34 + i * .15, 74 + [0, 4, 7, 12, 16, 19][i], .07); pop(34.85 + i * .117, 74 + [0, 2, 4, 7, 9, 12][i], .11); });
whoosh(36.85, 1.1, .5);

/* ---------- mix ---------- */
function reverb([L, R]) { // Freeverb: eight combs into four allpasses per side
  return [L, R].map((x, side) => { const out = new Float32Array(N), sp = side * 23;
    for (const d of [1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617]) { const n = Math.round((d + sp) * SR / 44100), b = new Float32Array(n); let p = 0, lp = 0; for (let i = 0; i < N; i++) { const y = b[p]; lp = y * .72 + lp * .28; b[p] = x[i] + lp * .83; out[i] += y; p = (p + 1) % n; } }
    for (const d of [556, 441, 341, 225]) { const n = Math.round((d + sp) * SR / 44100), b = new Float32Array(n); let p = 0; for (let i = 0; i < N; i++) { const y = b[p], v = out[i]; b[p] = v + y * .5; out[i] = y - v; p = (p + 1) % n; } }
    return out; });
}
const wet = reverb(send), pcm = Buffer.alloc(N * 4), kicks = [];
bars.forEach((_, i) => { if (i >= 2 && i < 13 && i !== 7) kicks.push(i * BAR, i * BAR + BEAT * 2); });
const duck = new Float32Array(N).fill(1); for (const k of kicks) for (let i = 0; i < .28 * SR; i++) { const j = Math.round(k * SR) + i; duck[j] = Math.min(duck[j], .72 + .28 * i / (.28 * SR)); }
const hp = [[0, 0], [0, 0]];
for (let i = 0; i < N; i++) for (let c = 0; c < 2; c++) {
  const t = i / SR; let v = music[c][i] * duck[i] + drums[c][i] * .8 + fx[c][i] * .8 + wet[c][i] * .035;
  const h = hp[c]; h[1] = .9965 * (h[1] + v - h[0]); h[0] = v; v = h[1]; // remove rumble under about 27 Hz
  v = Math.tanh(v * 1.1) * Math.min(1, t / .05) * Math.min(1, (DUR - t) / 1.6) ** 1.5;
  pcm.writeInt16LE(Math.round(Math.max(-1, Math.min(1, v * .85)) * 32767), i * 4 + c * 2);
}
const h = Buffer.alloc(44); h.write('RIFF'); h.writeUInt32LE(36 + pcm.length, 4); h.write('WAVEfmt ', 8); h.writeUInt32LE(16, 16); h.writeUInt16LE(1, 20); h.writeUInt16LE(2, 22); h.writeUInt32LE(SR, 24); h.writeUInt32LE(SR * 4, 28); h.writeUInt16LE(4, 32); h.writeUInt16LE(16, 34); h.write('data', 36); h.writeUInt32LE(pcm.length, 40);
writeFileSync(process.argv[2] || 'soundtrack.wav', Buffer.concat([h, pcm]));
