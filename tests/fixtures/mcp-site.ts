// A small local web site for the MCP tests: forms with labels, selects, a change-event
// listener, controls that move, covered and disabled buttons, and pages that log errors.
// It runs on loopback and records what the forms submit.

export interface McpTestSite {
  origin: string;
  submissions: Array<Record<string, unknown>>;
  stop(): Promise<void>;
}

const page = (title: string, body: string) =>
  `<!doctype html><html lang="en"><head><meta charset="utf-8"><title>${title}</title>` +
  `<style>body{font:16px sans-serif;margin:24px}label,input,select,textarea,button{display:block;margin:6px 0}` +
  `fieldset label{display:inline-block}.cover{position:fixed;inset:0;background:#fff8}</style></head><body>${body}</body></html>`;

const FORM = page("Registration", `
<h1>Register for the meetup</h1>
<form id="reg" novalidate>
  <label for="first">First name</label><input id="first" name="first" required>
  <label>Last name<input id="last" name="last" required></label>
  <input id="email" name="email" type="email" aria-label="Email address" required>
  <label for="role">Role</label>
  <select id="role" name="role"><option value="">Choose...</option><option value="dev">Developer</option><option value="design">Designer</option><option value="pm">Product manager</option></select>
  <fieldset><legend>Session</legend>
    <label><input type="radio" name="slot" value="am"> Morning</label>
    <label><input type="radio" name="slot" value="pm"> Afternoon</label>
  </fieldset>
  <label for="notes">Notes</label><textarea id="notes" name="notes"></textarea>
  <label><input type="checkbox" id="terms" name="terms"> I agree to the terms</label>
  <button type="submit" id="submit">Register</button>
</form>
<h2>Change log</h2><ol id="changes"></ol>
<p id="result" role="status"></p>
<script>
  const log = document.getElementById("changes");
  for (const el of document.querySelectorAll("#reg input, #reg select, #reg textarea")) {
    el.addEventListener("change", () => {
      const item = document.createElement("li");
      item.textContent = "changed " + (el.name || el.id) + "=" + (el.type === "checkbox" ? el.checked : el.value);
      log.append(item);
    });
  }
  document.getElementById("reg").addEventListener("submit", async (event) => {
    event.preventDefault();
    const data = Object.fromEntries(new FormData(event.target));
    if (!data.first || !data.email || !data.terms) { document.getElementById("result").textContent = "Please fill the required fields"; return; }
    const response = await fetch("/api/register", { method: "POST", body: JSON.stringify(data) });
    document.getElementById("result").textContent = response.ok ? "Registered " + data.first + " " + data.last : "Registration failed";
  });
</script>`);

// Executor Browse issue 14: change must fire when the user leaves the field.
const CHANGE = page("Change event", `
<input id="q" aria-label="Query" onchange="document.querySelector('output').textContent=this.value;document.getElementById('count').textContent=Number(document.getElementById('count').textContent)+1">
<button id="go">Save</button>
<output>unchanged</output>
<p>change events: <span id="count">0</span></p>`);

// Executor Browse issue 15: inputs named by explicit labels, wrapping labels and aria-label.
const LABELS = page("Labels", `
<label for="a">First</label><input id="a">
<label>Last<input id="b"></label>
<input aria-label="Email" id="c">
<span id="n1">Company</span> <input id="d" aria-labelledby="n1">
<input id="e" placeholder="Phone number">
<label for="f">Country</label><select id="f"><option>Norway</option><option>Peru</option></select>
<label><input type="checkbox" id="g"> Newsletter</label>`);

const COORDS = page("Coordinates", `
<button id="hit" style="position:fixed;left:100px;top:100px;width:120px;height:40px" onclick="document.getElementById('out').textContent='hit at '+event.clientX+','+event.clientY">Hit me</button>
<p id="out" role="status" style="margin-top:200px">no hit</p>`);

// Executor Browse issue 19: two forms with the same labels, and controls that move.
const TWO_FORMS = page("Two forms", `
<div id="top"></div>
<button id="banner" onclick="document.getElementById('top').innerHTML='<p>Announcement: doors open at nine</p><p>Bring a badge</p>'">Show banner</button>
<form id="a"><h2>Morning</h2><label>Attendee<input name="attendee"></label>
  <button type="button" onclick="document.getElementById('out').textContent='morning:'+this.form.attendee.value">Register</button></form>
<form id="b"><h2>Evening</h2><label>Attendee<input name="attendee"></label>
  <button type="button" onclick="document.getElementById('out').textContent='evening:'+this.form.attendee.value">Register</button></form>
<p id="out" role="status">nothing yet</p>
<button id="remove" onclick="document.getElementById('b').remove()">Remove evening form</button>`);

const DYNAMIC = page("Dynamic", `
<button id="load" onclick="setTimeout(()=>{document.getElementById('slot').textContent='Loaded!'},700)">Load</button>
<div id="slot" role="status">waiting</div>
<button id="fetch" onclick="fetch('/api/slow').then(()=>{document.getElementById('slot').textContent='Fetched'})">Fetch</button>
<button id="rename" onclick="document.getElementById('load').textContent='Something else'">Rename the first button</button>
<a href="/form">Go to the form</a>`);

const ERRORS = page("Errors", `
<p>Error page</p>
<button id="trigger" onclick="
  console.error('boom happened', { code: 7 });
  console.warn('careful now');
  fetch('/missing.json').catch(() => {});
  fetch('http://127.0.0.1:9/unreachable').catch(() => {});
  setTimeout(() => { throw new Error('uncaught later'); }, 20);
  document.getElementById('done').textContent = 'triggered';">Trigger problems</button>
<p id="done" role="status">idle</p>
<img src="/missing.png" alt="missing">`);

const BLOCKED = page("Blocked", `
<button id="disabled-btn" disabled>Cannot press</button>
<button id="covered-btn">Covered button</button>
<div class="cover" id="cover"></div>
<input id="plain" aria-label="Plain field">`);

const KEYS = page("Keys", `
<form id="f"><label>Search<input id="s" name="s"></label><button type="submit">Go</button></form>
<p id="r" role="status"></p><input id="t1" aria-label="First stop"><input id="t2" aria-label="Second stop">
<script>document.getElementById("f").addEventListener("submit",(e)=>{e.preventDefault();document.getElementById("r").textContent="searched "+document.getElementById("s").value})</script>`);

// JavaScript dialogs: each button blocks the page until the dialog is answered.
const DIALOGS = page("Dialogs", `
<button id="alert" onclick="alert('Fixture alert'); document.getElementById('out').textContent='alert accepted'">Alert</button>
<button id="confirm" onclick="document.getElementById('out').textContent = confirm('Fixture confirm') ? 'confirmed' : 'declined'">Confirm</button>
<button id="prompt" onclick="document.getElementById('out').textContent = 'prompt:' + prompt('Fixture prompt', 'initial')">Prompt</button>
<button id="later" onclick="setTimeout(() => alert('Late alert'), 300)">Alert later</button>
<p id="out" role="status">nothing yet</p>`);

// Whether the page's own globals are still the browser's: the MCP tools must not wrap them early.
const PROBE = page("Probe", `
<button id="probe" onclick="document.getElementById('out').textContent = 'console.error=' + native(console.error) + ' console.warn=' + native(console.warn) + ' fetch=' + native(window.fetch) + ' xhr.send=' + native(XMLHttpRequest.prototype.send)">Probe</button>
<p id="out" role="status">not probed</p>
<script>function native(f){return /\\[native code\\]/.test(Function.prototype.toString.call(f)) ? 'native' : 'wrapped'}</script>`);

// Fields whose text does not survive: one clears itself, one leaves the page, one is fine.
const TYPING = page("Typing", `
<label for="lossy">Lossy</label><input id="lossy" oninput="this.value=''">
<label for="mover">Mover</label><input id="mover" oninput="location.href='/form'">
<label for="fine">Fine</label><input id="fine">`);

const SEARCH = page("Search form", `
<form action="/dynamic" method="get"><label>Query<input name="q" id="q"></label><button type="submit">Search</button></form>`);

const SLOW_NAV = page("Slow navigation", `
<button id="other" onclick="document.title='clicked other'">Other</button>
<button id="nav" onclick="location.href='/slow-target'">Go slow</button>`);

export function startMcpTestSite(): McpTestSite {
  const submissions: Array<Record<string, unknown>> = [];
  const server = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    async fetch(request) {
      const { pathname } = new URL(request.url);
      const html = (body: string) => new Response(body, { headers: { "content-type": "text/html; charset=utf-8" } });
      switch (pathname) {
        case "/form": return html(FORM);
        case "/change": return html(CHANGE);
        case "/labels": return html(LABELS);
        case "/coords": return html(COORDS);
        case "/two-forms": return html(TWO_FORMS);
        case "/dynamic": return html(DYNAMIC);
        case "/errors": return html(ERRORS);
        case "/blocked": return html(BLOCKED);
        case "/keys": return html(KEYS);
        case "/dialogs": return html(DIALOGS);
        case "/probe": return html(PROBE);
        case "/typing": return html(TYPING);
        case "/search": return html(SEARCH);
        case "/slow-nav": return html(SLOW_NAV);
        case "/slow-target":
          await Bun.sleep(1200);
          return html(page("Slow target", "<p>arrived slowly</p>"));
        case "/api/slow":
          await Bun.sleep(900);
          return new Response("{}", { headers: { "content-type": "application/json" } });
        case "/api/register":
          submissions.push(JSON.parse(await request.text()) as Record<string, unknown>);
          return new Response("{}", { headers: { "content-type": "application/json" } });
        default: return new Response("not found", { status: 404 });
      }
    }
  });
  return {
    origin: "http://127.0.0.1:" + server.port,
    submissions,
    stop: async () => { await server.stop(true); }
  };
}
