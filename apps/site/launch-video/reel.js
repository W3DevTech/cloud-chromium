/* CloudChromium launch video. Every frame is a pure function of time: window.__seek(seconds). */
const DUR = window.__duration = 42;
const $ = (s, r = document) => r.querySelector(s), $$ = (s, r = document) => [...r.querySelectorAll(s)];
const cl = (v, a = 0, b = 1) => Math.min(b, Math.max(a, v)), mix = (a, b, p) => a + (b - a) * p;
const E = { l: p => p, o: p => 1 - (1 - p) ** 4, i: p => p ** 3, io: p => p < .5 ? 8 * p ** 4 : 1 - (-2 * p + 2) ** 4 / 2,
  b: p => 1 + 2.4 * (p - 1) ** 3 + 1.4 * (p - 1) ** 2 };
// k(t, [time, value], [time, value, ease], ...): eased keyframes
const k = (t, ...f) => { if (t <= f[0][0]) return f[0][1]; for (let i = 1; i < f.length; i++) if (t < f[i][0]) { const a = f[i - 1], b = f[i]; return mix(a[1], b[1], E[b[2] || 'io']((t - a[0]) / (b[0] - a[0]))); } return f.at(-1)[1]; };
const inn = (t, a, d = .6, e = 'o') => E[e](cl((t - a) / d));
const stage = $('#stage');
const el = (html, parent = stage) => { const x = document.createElement('div'); x.innerHTML = html; return parent.appendChild(x.firstElementChild); };
const st = (e, o) => { for (const n in o) e.style[n] = o[n]; };
const tf = (e, x, y, s = 1, r = 0) => { e.style.transform = `translate(${x}px,${y}px) scale(${s}) rotate(${r}deg)`; };
const show = (e, o) => { e.style.opacity = o; e.style.visibility = o > .002 ? 'visible' : 'hidden'; };

/* ---------- four skies ---------- */
const SKY = {
  blue: { bg: '#1a62d8', c: ['#3f86ee', '#a9cdfb', '#dbeafe'], tint: '#c3dcfc', col: '#1a62d8' },
  coral: { bg: '#c8412a', c: ['#e8694a', '#ffb48f', '#ffe0cd'], tint: '#ffd3bd', col: '#b53722' },
  teal: { bg: '#0b686b', c: ['#1f8a8a', '#8fd2c8', '#d3efe9'], tint: '#bfe6dd', col: '#0b686b' },
  navy: { bg: '#0c1238', c: ['#1d2a66', '#4a5cab', '#b9c4f0'], tint: '#c9d2f6', col: '#1d2a66' },
};
const bodies = {
  blue: '<circle r="120" fill="#ffe27a"/>',
  coral: '<circle r="190" fill="#ffc56b"/>',
  teal: '<circle r="150" fill="#e9f6f1"/><circle cx="50" cy="-40" r="20" fill="#c6e4dc"/><circle cx="75" cy="45" r="30" fill="#c6e4dc"/><circle cx="-30" cy="70" r="13" fill="#c6e4dc"/>',
  navy: '<path d="M0-120a120 120 0 1 0 106 178a96 96 0 0 1-106-178z" fill="#fff3c9"/>',
};
const bodyAt = { blue: [262, 420], coral: [1660, 440], teal: [1672, 410], navy: [1690, 420] };
const puffs = [0, 1, 2].map(n => { let s = ''; for (let i = 0; i < 24; i++) s += `<circle cx="${-500 + i * 130}" cy="${[0, -48, 6, -62, -14, -40, 10][(i * 3 + n * 2) % 7]}" r="${[112, 128, 100, 140, 118][(i * 2 + n) % 5]}"/>`; return s + '<rect x="-700" y="20" width="3400" height="900"/>'; });
const P = {};
for (const n in SKY) {
  const s = SKY[n];
  const stars = n !== 'navy' ? '' : Array.from({ length: 70 }, (_, i) => `<circle class="star" cx="${(i * 397 + 60) % 1920}" cy="${(i * 263 + 30) % 760}" r="${1.6 + i % 3}" fill="#fff"/>`).join('');
  const pane = el(`<div class="pane" style="background:${s.bg}"><svg viewBox="0 0 1920 1080">${stars}<g class="sun">${bodies[n]}</g>${[0, 1].map(i => `<g class="cl" fill="${s.c[i]}">${puffs[i]}</g>`).join('')}</svg><div class="mid"></div><svg viewBox="0 0 1920 1080"><g class="cl" fill="${s.c[2]}">${puffs[2]}</g></svg></div>`);
  P[n] = { pane, mid: $('.mid', pane), sun: $('.sun', pane), cls: $$('.cl', pane), stars: $$('.star', pane), n };
}
// rise 0..1 clouds up, drift by time, body offset dx, front cloud height lift
function sky(p, t, rise = 1, o = {}) {
  const { px = 0, low = 0 } = o, [bx, by] = o.body || bodyAt[p.n];
  p.sun.setAttribute('transform', `translate(${bx + px * .15},${by + (1 - rise) * 620})`);
  p.cls.forEach((c, i) => c.setAttribute('transform', `translate(${-120 + Math.sin(t * .22 + i * 2) * 46 - t * (4 + i * 5) + px * (.3 + i * .3)},${[850, 930, 1125][i] + (1 - rise) * (420 + i * 160) + low * (i + 1) * 40})`));
  p.stars.forEach((s, i) => s.setAttribute('opacity', .45 + .55 * Math.abs(Math.sin(t * 1.3 + i * 1.7))));
}
const paneOn = (p, z, clip = 'none') => st(p.pane, { visibility: 'visible', zIndex: z, clipPath: clip });

/* ---------- browser windows ---------- */
const grid = '<svg width="28" height="28" viewBox="0 0 16 16" fill="none" stroke="#1b2136" stroke-width="1.6"><rect x="2" y="2" width="4.500" height="4.500" rx="1"/><rect x="9.500" y="2" width="4.500" height="4.500" rx="1"/><rect x="2" y="9.500" width="4.500" height="4.500" rx="1"/><rect x="9.500" y="9.500" width="4.500" height="4.500" rx="1"/></svg>';
const cloudIco = '<svg width="30" height="22" viewBox="0 0 34 26"><path d="M9 25a8 8 0 0 1-1-15.900A10 10 0 0 1 27 9.500 7.800 7.800 0 0 1 26 25z" fill="#1a62d8"/></svg>';
function win(pane, name, init, tabs, url, body, bar) {
  const s = SKY[pane];
  return el(`<div class="win" style="background:${s.tint}"><div class="side"><div class="who"><i style="background:${s.col}">${init}</i>${name}</div>${tabs.map((x, i) => `<div class="tab ${i ? '' : 'on'}">${x}</div>`).join('')}<div class="dots">${Object.keys(SKY).map(c => `<b style="background-color:${SKY[c].bg};box-shadow:${c === pane ? '0 0 0 4px #0c1238' : 'none'}"></b>`).join('')}</div></div><div class="page"><div class="url"><span>${url}</span>${grid}</div><div class="body">${body}</div><div class="bar" style="background:${s.col}">${bar}</div></div></div>`, P[pane].mid);
}
const rows = r => r.map(x => `<div class="row"><strong>${x[0]}</strong><span>${x[1]}</span></div>`).join('');
const inbox = (who, col, r) => `<div class="head"><h3>Inbox</h3><em style="color:${col}">${who}</em></div>${rows(r)}`;
const W = {
  home: win('blue', 'Personal', 'M', ['Inbox', 'Sourdough, day three', 'Flights to Lisbon'], 'mail.example', inbox('maya@home.example', '#1a62d8', [['Dad', 'Call me when you land'], ['Lisbon Rail', 'Your seats for Saturday'], ['Priya', 'The photos from the lake'], ['Library', 'Two books are due on Friday']]), 'Signed in as Maya, at home'),
  work: win('coral', 'Work', 'M', ['Inbox', 'Spring roadmap', 'Team calendar', 'Flights to Lisbon'], 'mail.example', inbox('maya@studio.example', '#b53722', [['Leo', 'Notes from this morning’s review'], ['Finance', 'Invoice 2041 is approved'], ['Noor', 'New drawings for the lobby'], ['Calendar', 'Planning moved to 3 pm']]), 'Signed in as Maya, at the studio'),
  doc: win('coral', 'Work', 'M', ['Lobby notes', 'Inbox', 'Team calendar'], 'docs.example/lobby-notes', '<div class="head"><h3>Lobby notes</h3></div><p id="typed" style="font-size:27px;line-height:1.6;max-width:620px"></p><div class="note">Agent started “Compare train times” · Work</div><div class="card"><strong>Agent needs you</strong><b>Compare train times</b><br>“Please sign in to the train site, then press Hand back.”<span class="pill" id="open">Open Space</span></div>', 'Signed in as Maya, at the studio'),
  train: win('teal', 'Agent', 'A', ['Lisbon to Porto', 'Seat types'], 'trains.example/lisbon-porto', '<div class="scan"></div><div class="head"><h3>Lisbon to Porto</h3><em style="color:#0b686b">4 trains</em></div>' + rows([['07:00', 'Arrives 10:10, direct'], ['08:30', 'Arrives 11:44, direct'], ['09:39', 'Arrives 12:52, one change'], ['11:00', 'Arrives 14:08, direct']]), 'Agent is working: Compare train times'),
  sign: win('teal', 'Agent', 'A', ['Sign in', 'Lisbon to Porto'], 'trains.example/sign-in', '<div class="head"><h3>Sign in to see your fares</h3></div><div class="field" id="f1"></div><div class="field" id="f2"></div><div id="ok" style="margin-top:26px;font-weight:700;font-size:26px;color:#0b686b">Signed in. Over to you, agent.</div>', '<span id="barT">You have control</span><span class="pill" id="hand" style="color:#0b686b">Hand back</span>'),
  local: win('navy', 'Cloud', 'C', ['Weekly notes', 'Export queue', `${cloudIco}December report`], 'reports.example/december', '<div class="head"><h3>December report</h3><em style="color:#1d2a66">Cloud tab, connected</em></div><svg width="820" height="400" id="ch1"></svg>', 'Running on another machine'),
};
const typed = 'The oak panels arrive on Tuesday. Noor wants the desk moved closer to the window, so the plan needs one more look before Friday. I’ll ask Leo to bring the new samples.';

/* ---------- cloud scene ---------- */
const N = P.navy;
const bigCloud = el('<div style="position:absolute;left:0;top:0;width:900px;height:620px"><svg viewBox="0 0 900 620" width="900" height="620"><g fill="#4a5cab"><circle cx="190" cy="390" r="170"/><circle cx="400" cy="240" r="225"/><circle cx="660" cy="350" r="195"/><rect x="60" y="370" width="780" height="190" rx="95"/></g><rect x="235" y="190" width="430" height="290" rx="24" fill="#dbeafe"/><rect x="255" y="212" width="390" height="246" rx="14" fill="#fff"/><g id="ch2"></g></svg></div>', N.mid);
const link = el('<svg style="position:absolute;inset:0;width:1920px;height:1080px" viewBox="0 0 1920 1080"><defs><mask id="lm"><path id="lmp" d="M330 566C560 860 960 880 1330 560" fill="none" stroke="#fff" stroke-width="40"/></mask></defs><path d="M330 566C560 860 960 880 1330 560" fill="none" stroke="#ffe27a" stroke-width="10" stroke-linecap="round" stroke-dasharray="2 26" id="lp" mask="url(#lm)"/></svg>', N.mid);
const bars = (host, x, y, w, h, p, t) => { host.innerHTML = [.45, .7, .55, .9, .75, 1].map((v, i) => { const q = E.o(cl((p - i * .09) / .55)), bw = w / 6 * .66, hh = h * v * q; return `<rect x="${x + i * w / 6}" y="${y + h - hh}" width="${bw}" height="${hh}" rx="${bw * .16}" fill="${['#1a62d8', '#c8412a', '#0b686b'][i % 3]}"/>`; }).join(''); };

/* ---------- words ---------- */
const H = {};
const head = (id, text, y, size) => { const e = el(`<div class="h" style="top:${y}px;z-index:60;${size ? `font-size:${size}px` : ''}">${text.split('\n').map(l => l.split(' ').map(w => `<span class="w"><span>${w}</span></span>`).join(' ')).join('<br>')}</div>`); H[id] = { e, w: $$('.w>span', e) }; };
function word(id, t, a, b) { const { e, w } = H[id]; const on = t >= a && t < b + .5; e.style.visibility = on ? 'visible' : 'hidden'; if (!on) return; w.forEach((s, i) => { const p = inn(t, a + i * .07, .75), q = E.i(cl((t - b - i * .025) / .32)); s.style.transform = `translateY(${(1 - p) * 125 - q * 125}%) rotate(${(1 - p) * 7}deg)`; }); }
head('one', 'One browser.', 190, 220); head('sep', 'Separate lives.', 190, 220);
head('site', 'One mail site.', 74); head('two', 'Two of you, both signed in.', 74); head('move', 'Move a tab across.', 74);
head('keys', 'Switch in a keystroke.', 74); head('agent', 'Your agent works beside you.', 74); head('stuck', 'It asks when it’s stuck.', 74); head('hand', 'You help, then hand back.', 74);
head('cloud', 'Some tabs live in the cloud.', 74); head('name', 'CloudChromium', 356, 190);
const sub = (text, y) => el(`<div class="sub" style="top:${y}px;z-index:60">${text}</div>`);
const sLogin = sub('Your logins never go with it.', 206), sEnd = sub('One browser. Separate lives.', 586), sEnd2 = sub('<span style="background:#0c1238;border-radius:99px;padding:12px 32px">Free and open source, for macOS and Linux. An early, unsigned build.</span>', 806);
sEnd.style.fontSize = '52px'; sEnd2.style.fontSize = '27px';
const tagA = el('<div class="tag" style="top:206px;z-index:60">Coming in the next release</div>'), tagC = el('<div class="tag" style="top:206px;z-index:60">Experimental, off by default</div>');
const url = el('<div class="tag d" style="top:690px;z-index:60;background:#ffe27a;color:#0c1238;font-size:38px;font-weight:800;padding:14px 42px">cloudchromium.w3dev.app</div>');
const logo = el('<img src="../../../scripts/chromium/cloudchromium-icon.png" style="position:absolute;left:830px;top:96px;width:260px;height:260px;z-index:60">');
const labs = ['Personal', 'Work', 'Agent', 'Cloud'].map((n, i) => el(`<div class="lab" style="background:#0c1238;color:#fff;left:${110 + i * 480}px;z-index:55">${n}</div>`));
const fly = el('<div class="tab on" style="position:absolute;left:0;top:0;width:254px;z-index:58;box-shadow:0 24px 50px rgba(8,12,40,.45);transform-origin:0 0">Flights to Lisbon</div>');
const kA = el('<div class="key" style="width:260px;left:0;top:0;z-index:57">Alt</div>'), kS = el('<div class="key" style="width:190px;left:0;top:0;z-index:57">S</div>');
const cur = el('<div style="position:absolute;left:0;top:0;z-index:80"><svg id="cur" viewBox="0 0 32 32"><path d="M4 2l22 12-10 2.500L11 28z" fill="#0c1238" stroke="#fff" stroke-width="2" stroke-linejoin="round"/></svg></div>'), ring = el('<div class="ring" style="z-index:79"></div>');

/* where an element inside a window sits on screen for a given window transform */
const local = (w, e) => { let x = e.offsetWidth / 2, y = e.offsetHeight / 2; while (e !== w) { x += e.offsetLeft; y += e.offsetTop; e = e.offsetParent; } return [x, y]; };
const at = (pos, [x, y]) => [pos[0] + 620 + (x - 620) * pos[2], pos[1] + 350 + (y - 350) * pos[2]];
let pt; // measured once
const CX = 340, CY = 262;

function cursor(t, keys, clicks) {
  const on = t >= keys[0][0] && t <= keys.at(-1)[0] + .3; cur.style.visibility = on ? 'visible' : 'hidden'; ring.style.visibility = 'hidden'; if (!on) return;
  const x = k(t, ...keys.map(q => [q[0], q[1][0]])), y = k(t, ...keys.map(q => [q[0], q[1][1]]));
  let s = 1; for (const c of clicks) { const d = (t - c) / .3; if (d > -.4 && d < 1) s = 1 - .22 * Math.sin(cl((d + .4) / 1.4) * Math.PI); const r = (t - c) / .55; if (r > 0 && r < 1) { st(ring, { visibility: 'visible', opacity: 1 - r }); tf(ring, x, y, .3 + E.o(r) * 1.1); } }
  tf(cur, x, y, s); cur.style.opacity = Math.min(cl((t - keys[0][0]) / .2), 1 - cl((t - keys.at(-1)[0]) / .3));
}

window.__seek = t => {
  if (!pt) pt = { dot: local(W.home, $$('.dots b', W.home)[1]), tabA: local(W.home, $$('.tab', W.home)[2]), tabB: local(W.work, $$('.tab', W.work)[3]), open: local(W.doc, $('#open')), hand: local(W.sign, $('#hand')), f1: local(W.sign, $('#f1')) };
  t = cl(t, 0, DUR);
  for (const n in P) P[n].pane.style.visibility = 'hidden';
  for (const n in W) W[n].style.visibility = 'hidden';
  cur.style.visibility = ring.style.visibility = 'hidden';
  [fly, kA, kS, sLogin, sEnd, sEnd2, tagA, tagC, url, logo, ...labs].forEach(e => show(e, 0));
  st(bigCloud, { visibility: 'hidden' }); st(link, { visibility: 'hidden' });
  const place = (w, x, y, s = 1, r = 0) => { w.style.visibility = 'visible'; tf(w, x, y, s, r); };
  const float = Math.sin(t * 1.4) * 5;
  const tag = (e, a, b) => { const p = inn(t, a, .5, 'b') * (1 - cl((t - b) / .25)); show(e, cl(p)); e.style.transform = `translate(-50%,${(1 - p) * 26}px) scale(${.9 + .1 * p})`; };
  const fade = (e, a, b) => { const p = inn(t, a, .6); show(e, p * (1 - cl((t - b) / .3))); tf(e, 0, (1 - p) * 30); };

  /* 1. One browser. Separate lives.  0 - 5.0 */
  const intro = t < 5.3;
  if (intro) {
    const rise = inn(t, -.35, 1.9);
    ['blue', 'coral', 'teal', 'navy'].forEach((n, i) => {
      const a = 1.95 + (i - 1) * .13, p = i ? E.io(cl((t - a) / .75)) : 1;
      const out = i ? E.io(cl((t - 4.35 - (3 - i) * .06) / .65)) : 0;
      if (p <= 0 || out >= 1) return;
      const l = 480 * i, top = i % 2 ? (1 - p) * 1080 : 0, bot = i % 2 ? 0 : (1 - p) * 1080;
      sky(P[n], t, i ? .55 + .45 * inn(t, a + .1, 1.2) : rise, { body: [[250, 640], [720, 610], [1220, 560], [1690, 590]][i] });
      if (!i) sky(P[n], t, rise, { body: [262, k(t, [0, 640], [4.3, 640], [5.1, 420])] });
      paneOn(P[n], 10 + i, i ? `inset(${top}px ${mix(1920 - l - 480, 0, 0)}px ${bot}px ${l + out * 480}px)` : 'none');
      if (i) P[n].pane.style.clipPath = `inset(${top}px ${1920 - l - 480}px ${bot + 0}px ${l}px)`;
      if (out > 0) P[n].pane.style.clipPath = i % 2 ? `inset(${out * 1080}px ${1920 - l - 480}px 0 ${l}px)` : `inset(0 ${1920 - l - 480}px ${out * 1080}px ${l}px)`;
    });
    word('one', t, .35, 1.85); word('sep', t, 2.35, 4.3);
    labs.forEach((e, i) => { const p = inn(t, 2.75 + i * .1, .6, 'b'), q = E.i(cl((t - 4.2 - i * .04) / .3)); show(e, cl(p) * (1 - q)); tf(e, 0, 900 + (1 - p) * 90 + q * 60, .85 + .15 * p); });
  } else { word('one', t, .35, 1.85); word('sep', t, 2.35, 4.3); }

  /* 2. Two accounts  4.7 - 12.2,  3. Move a tab  12.2 - 17 */
  if (t >= 4.7 && t < 17.6) {
    const sp = k(t, [9.3, 0], [10.3, 1]), dv = [CX, k(t, [4.7, 1120], [5.7, CY, 'o']) + float, 1];
    const hp = [mix(CX, -128, sp), mix(dv[1], 262, sp), mix(1, .7, sp)], wp = [mix(CX, 808, sp), mix(CY + float, 262, sp), mix(1, .7, sp)];
    if (t >= 5.3) { sky(P.blue, t, 1, { px: -sp * 160 }); paneOn(P.blue, 10); }
    place(W.home, ...hp);
    $$('.row', W.home).forEach((r, i) => { const p = inn(t, 5.45 + i * .11, .6); r.style.opacity = p; tf(r, 0, (1 - p) * 34); });
    const d = at([CX, CY + float, 1], pt.dot), r = k(t, [7.75, 0], [8.65, 2100, 'io']);
    if (t >= 7.75) {
      sky(P.coral, t, .5 + .5 * inn(t, 7.8, 1.2), { px: sp * 160 }); place(W.work, ...wp);
      paneOn(P.coral, 12, t < 8.7 ? `circle(${r}px at ${d[0]}px ${d[1]}px)` : `inset(0 0 0 ${sp * 960}px)`);
      $$('.row', W.work).forEach((e, i) => { const p = inn(t, 8 + i * .1, .6); e.style.opacity = p; tf(e, 0, (1 - p) * 34); });
    }
    cursor(t, [[6.5, [1500, 1000]], [7.5, [d[0] - 2, d[1]]], [8.0, [d[0], d[1]]]], [7.65]);
    // tab moving
    const a = at(hp, pt.tabA), b = at(wp, pt.tabB), tabs = $$('.tab', W.home), dst = $$('.tab', W.work)[3];
    const m = E.io(cl((t - 13.2) / 1.35)), lift = inn(t, 12.75, .4), land = cl((t - 14.55) / .25), s = .7 * (1 + .25 * Math.sin(Math.PI * cl(lift * .5 + m * .5)));
    dst.style.opacity = land >= 1 ? 1 : 0;
    dst.style.background = t > 14.7 && t < 17.6 ? '#fff' : 'transparent';
    tabs[2].style.opacity = t < 12.75 ? 1 : k(t, [12.75, 1], [13, .35], [15, .35], [15.4, 0]);
    if (t >= 12.75 && t < 14.85) { show(fly, 1); const x = mix(a[0], b[0], m), y = mix(a[1], b[1], m) - Math.sin(m * Math.PI) * 210 - lift * 18 * (1 - m); tf(fly, x - 127 * s, y - 26 * s, s, Math.sin(m * Math.PI) * -5); show(fly, 1 - cl((t - 14.6) / .2)); }
    if (t > 11.9) { const g = at(hp, pt.tabA); cursor(t, [[11.95, [900, 1000]], [12.65, g], [13.2, [g[0], g[1] - 18]], [14.55, b], [15, [b[0] + 60, b[1] + 80]]], [12.7]); if (t > 13.2 && t < 14.55) tf(cur, mix(a[0], b[0], m), mix(a[1], b[1], m) - Math.sin(m * Math.PI) * 210 - 18 * (1 - m)); }
  }
  word('site', t, 5.1, 7.6); word('two', t, 8.2, 11.9); word('move', t, 12.4, 16.6); fade(sLogin, 14.7, 16.5);

  /* 4. Alt+S  16.9 - 21 */
  if (t >= 16.8 && t < 21.3) {
    const hits = [18.1, 18.95, 19.8], order = [['blue', W.home], ['teal', W.train], ['navy', W.local], ['coral', W.doc]];
    order.forEach(([n, w], i) => {
      const a = i ? hits[i - 1] + .04 : 16.8, p = i ? E.io(cl((t - a) / .62)) : inn(t, 16.8, .9, 'io'), nx = i < 3 ? E.io(cl((t - hits[i] - .04) / .62)) : 0;
      if (p <= 0 || nx >= 1) return;
      sky(P[n], t, 1, { px: (1 - p) * 500 - nx * 300 });
      paneOn(P[n], 20 + i, i ? `inset(0 0 0 ${(1 - p) * 1920}px)` : `inset(0 ${(1 - p) * 960}px 0 0)`);
      place(w, CX + (i ? (1 - p) * 700 : (1 - p) * -468) - nx * 420, CY + float, i ? 1 : mix(.7, 1, p));
    });
    if (t < 17.6) { $$('.tab', W.home)[2].style.opacity = 0; }
    const press = hits.reduce((v, h) => v + (Math.abs(t - h - .02) < .15 ? Math.cos((t - h - .02) / .15 * Math.PI / 2) : 0), 0), p = inn(t, 17.2, .6, 'b'), q = E.i(cl((t - 20.6) / .35));
    [[kA, 725], [kS, 1005]].forEach(([e, x], i) => { const held = i ? press : inn(t, 17.95, .1) * (1 - cl((t - 20.1) / .15)); show(e, cl(p) * (1 - q)); tf(e, x, 838 + (1 - p) * 260 + held * 14 + q * 200); e.style.boxShadow = `0 ${18 - held * 14}px 0 #b7c9ea, 0 ${50 - held * 20}px 60px rgba(8,12,40,.4)`; });
  }
  word('keys', t, 17.1, 20.5);

  /* 5. Agent  21 - 31.6 */
  const doc = W.doc, note = $('.note', doc), card = $('.card', doc);
  const n = Math.floor(cl((t - 20.9) / 5.6) * typed.length); $('#typed').innerHTML = typed.slice(0, n) + `<span style="display:inline-block;width:3px;height:1.1em;vertical-align:-.2em;background:${n < typed.length || t % 1 < .5 ? '#1b2136' : 'transparent'}"></span>`;
  { const p = inn(t, 21.7, .5) * (1 - cl((t - 24) / .5)); show(note, p); tf(note, 0, (1 - inn(t, 21.7, .5)) * -20); const c = inn(t, 26.1, .6, 'b') * (1 - cl((t - 28.2) / .1)); show(card, cl(c)); card.style.transform = `translateY(${(1 - c) * -30}px) scale(${.8 + .2 * c})`; }
  const y = 268;
  if (t >= 21.3 && t < 28.6) {
    const s = k(t, [22.8, 0], [23.8, 1], [25.6, 1], [26.3, 0]);
    const dp = [mix(CX, -128, s), mix(CY + float, y, s), mix(1, .7, s)];
    sky(P.coral, t, 1, { px: -s * 200 }); paneOn(P.coral, 20); place(doc, ...dp);
    if (s > 0) { sky(P.teal, t, .6 + .4 * s, { px: (1 - s) * 400 }); paneOn(P.teal, 22, `inset(0 0 0 ${mix(1920, 960, s)}px)`); place(W.train, mix(1500, 808, s), y, .7); }
    const o = at([CX, CY + float, 1], pt.open);
    if (t > 26.6) cursor(t, [[26.75, [900, 1010]], [27.5, o], [28.2, o]], [27.65]);
    if (t >= 27.72) { paneOn(P.teal, 24, `circle(${k(t, [27.72, 0], [28.55, 2100])}px at ${o[0]}px ${o[1]}px)`); sky(P.teal, t, .6 + .4 * inn(t, 27.72, 1)); W.train.style.visibility = 'hidden'; place(W.sign, CX, CY + float); }
  }
  { const sc = $('.scan'), i = cl((t - 23.6) / .5, 0, 3.99), f = Math.floor(i), y0 = 100 + (f + E.io(cl((i - f) * 2.2))) * 74; const rs = $$('.row', W.train); sc.style.opacity = t > 23.5 || (t > 18 && t < 21) ? .8 : 0; if (rs[0].offsetTop) { const q = cl(i, 0, 3); const f2 = Math.floor(q); const g = E.io(q - f2); const A = rs[f2].offsetTop, B = rs[Math.min(3, f2 + 1)].offsetTop; st(sc, { top: mix(A, B, g) + 'px', height: rs[0].offsetHeight + 'px' }); } }
  if (t >= 28.6 && t < 32.6) { sky(P.teal, t, 1); paneOn(P.teal, 20); place(W.sign, CX, CY + float); }
  { const u = 'maya@home.example', a = Math.floor(cl((t - 28.9) / .5) * u.length), b = Math.floor(cl((t - 29.5) / .4) * 10); $('#f1').textContent = u.slice(0, a); $('#f2').textContent = '•'.repeat(b);
    const h = [at([CX, CY + float, 1], pt.hand)][0], back = t >= 30.75, okp = inn(t, 30, .4); $('#ok').style.opacity = okp; tf($('#ok'), 0, (1 - okp) * 16); $('#barT').textContent = back ? 'Agent is working: Compare train times' : 'You have control'; $('#hand').style.visibility = W.sign.style.visibility === 'visible' && !back ? 'visible' : 'hidden';
    if (t >= 28.6 && t < 31.6) cursor(t, [[28.65, [1500, 1000]], [29.2, [1130, 640]], [29.9, [1130, 640]], [30.5, h], [31.1, h]], [30.65]); }
  word('agent', t, 21.1, 25.6); word('stuck', t, 26.1, 28); word('hand', t, 28.5, 31.6); tag(tagA, 21.9, 31.5);

  /* 6. Cloud  31.8 - 37 */
  if (t >= 31.8 && t < 37.7) {
    const p = E.io(cl((t - 31.8) / .9)), sp = k(t, [33, 0], [34, 1]);
    sky(N, t, .4 + .6 * inn(t, 32, 1.6), { low: 1.2, body: [165, 205] }); paneOn(N, 30, `inset(${(1 - p) * 1080}px 0 0 0)`);
    const wp = [mix(CX, -90, sp), mix(CY + (1 - p) * 500, 262, sp) + float, mix(1, .7, sp)]; place(W.local, ...wp);
    const c = inn(t, 33.3, 1.2); st(bigCloud, { visibility: 'visible', opacity: cl(c * 1.5) }); tf(bigCloud, 980 + (1 - c) * 500, 240 - Math.sin(t * 1.1) * 12, 1);
    link.style.visibility = t > 34 ? 'visible' : 'hidden';
    const end = [1215, 590 - Math.sin(t * 1.1) * 12], path = `M${wp[0] + 1070} 700C${wp[0] + 1150} 900 1130 880 ${end[0]} ${end[1]}`;
    const lp = $('#lp'), lm = $('#lmp'); lp.setAttribute('d', path); lm.setAttribute('d', path); const L = lm.getTotalLength(); lm.setAttribute('stroke-dasharray', L); lm.setAttribute('stroke-dashoffset', L * (1 - E.io(cl((t - 34) / 1)))); lp.setAttribute('stroke-dashoffset', -t * 60);
    bars($('#ch2'), 290, 240, 330, 190, cl((t - 34.7) / 1.3)); bars($('#ch1'), 10, 10, 780, 360, cl((t - 34.95) / 1.3));
    const tb2 = $$('.tab', W.local); tb2.forEach((e, i) => { e.classList.toggle('on', i === 2); });
  } else if (t < 31.8) { bars($('#ch1'), 10, 10, 780, 360, 1); $$('.tab', W.local).forEach((e, i) => e.classList.toggle('on', i === 2)); }
  word('cloud', t, 32.3, 36.7); tag(tagC, 33.1, 36.6);

  /* 7. End  37 - 42 */
  if (t >= 36.9) {
    ['blue', 'coral', 'teal', 'navy'].forEach((q, i) => {
      const p = E.io(cl((t - 36.9 - i * .1) / .75)); if (p <= 0) return;
      sky(P[q], t, .5 + .5 * inn(t, 37.1 + i * .1, 1.4), { body: [[150, 900], [720, 1000], [1220, 1000], [1700, 830]][i], low: .4 });
      W.home.style.visibility = 'hidden'; if (q === 'navy') { W.local.style.visibility = t < 37.7 ? 'visible' : 'hidden'; }
      const l = 480 * i, e = i % 2 ? `inset(${(1 - p) * 1080}px ${1440 - l}px 0 ${l}px)` : `inset(0 ${1440 - l}px ${(1 - p) * 1080}px ${l}px)`;
      if (q === 'navy' && t < 37.95) return; // the night sky is already there; it becomes the fourth panel
      paneOn(P[q], 40 + i, e);
    });
    if (t < 37.95) { paneOn(N, 30); bigCloud.style.opacity = 1 - cl((t - 36.9) / .5); link.style.opacity = 1 - cl((t - 36.9) / .3); W.local.style.opacity = 1 - cl((t - 37) / .5); if (t > 37.7) sky(N, t, 1, { body: [1700, 830], low: .4 }); }
    const p = inn(t, 37.75, .8, 'b'); show(logo, cl(p)); tf(logo, 0, (1 - p) * 120 + float, .7 + .3 * p);
    const u = inn(t, 38.9, .6, 'b'); show(url, cl(u)); url.style.transform = `translate(-50%,${(1 - u) * 40}px) scale(${.9 + .1 * u})`;
  } else { W.local.style.opacity = 1; link.style.opacity = 1; }
  word('name', t, 38, 99); fade(sEnd, 38.5, 99); fade(sEnd2, 39.3, 99);
};
addEventListener('load', () => document.fonts.ready.then(() => { const h = location.hash; if (h === '#play') { const z = performance.now(); const f = () => { __seek((performance.now() - z) / 1000 % DUR); requestAnimationFrame(f); }; f(); } else __seek(h.startsWith('#t=') ? +h.slice(3) : 0); }));
