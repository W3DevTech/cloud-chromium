# A page that reports what reached it, one JSON line per event.
#   python3 -I test-page.py <log file> [port]
# "agent": "A" is a browser whose User-Agent says Headless (the cloud worker), "B" any other.
import json, http.server, time, sys
LOG = sys.argv[1]
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 8765
PAGE = """<!doctype html><meta charset=utf-8><title>Fixture</title>
<style>
 :root{color-scheme:light dark} body{margin:0;font:16px sans-serif;background:#fff;color:#111;height:3000px}
 @media (prefers-color-scheme:dark){body{background:#111;color:#eee}}
 .b{position:absolute;left:20px;width:220px;height:32px}
 #t{position:absolute;left:300px;top:20px;width:500px;height:32px}
 #a{position:absolute;left:300px;top:70px;width:500px;height:120px}
 #words{position:absolute;left:300px;top:220px;font-size:28px}
 #info{position:absolute;left:300px;top:290px;font:14px monospace;white-space:pre}
</style>
<button class=b style=top:20px onclick="alert('hello from the page');L('alert-closed')">alert</button>
<button class=b style=top:60px onclick="L('confirm',confirm('yes or no?'))">confirm</button>
<button class=b style=top:100px onclick="L('prompt',prompt('your name?','x'))">prompt</button>
<button class=b style=top:140px onclick="L('popup',!!window.open('/second?from=open'))">window.open</button>
<a class=b style=top:180px target=_blank href="/second?from=blank">blank link</a>
<a class=b style=top:220px href="/dl">download</a>
<input class=b style=top:260px type=file id=f>
<button class=b style=top:300px onclick="navigator.clipboard.writeText('copied-by-page').then(()=>L('writeText','ok'),e=>L('writeText',String(e)))">clipboard write</button>
<input id=t placeholder=field><textarea id=a></textarea>
<div id=words>alpha bravo charlie delta</div><div id=info></div>
<script>
const L=(k,v)=>fetch('/log',{method:'POST',body:JSON.stringify({k,v,p:location.pathname})});
const t=document.getElementById('t'),a=document.getElementById('a');
t.oninput=()=>L('field',t.value); a.oninput=()=>L('area',{len:a.value.length,head:a.value.slice(0,40)});
addEventListener('paste',e=>L('paste',e.clipboardData.getData('text').length));
addEventListener('keydown',e=>{if(e.ctrlKey||e.altKey||e.metaKey||e.key.length>1)L('key',(e.ctrlKey?'C-':'')+(e.shiftKey?'S-':'')+(e.altKey?'A-':'')+(e.metaKey?'M-':'')+e.key)});
addEventListener('click',e=>L('click',[e.clientX,e.clientY,e.detail]));
addEventListener('dblclick',()=>L('dblclick',String(getSelection())));
addEventListener('mouseup',()=>{const s=String(getSelection());if(s)L('selection',s)});
addEventListener('contextmenu',e=>L('contextmenu',[e.clientX,e.clientY]));
let st;addEventListener('scroll',()=>{clearTimeout(st);st=setTimeout(()=>L('scroll',Math.round(scrollY)),400)});
const dark=matchMedia('(prefers-color-scheme:dark)');
const info=()=>{const i={w:innerWidth,h:innerHeight,dpr:devicePixelRatio,dark:dark.matches,vis:document.visibilityState,ua:navigator.userAgent.includes('Headless')};document.getElementById('info').textContent=JSON.stringify(i);L('info',i)};
addEventListener('resize',info);dark.onchange=info;document.addEventListener('visibilitychange',info);info();
document.getElementById('f').onchange=e=>L('file',e.target.files[0]&&e.target.files[0].name);
</script>"""
class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def send(self, body, ctype="text/html; charset=utf-8", extra=()):
        b = body.encode(); self.send_response(200)
        self.send_header("Content-Type", ctype); self.send_header("Content-Length", str(len(b)))
        self.send_header("Cache-Control", "no-store")
        for k, v in extra: self.send_header(k, v)
        self.end_headers(); self.wfile.write(b)
    def do_GET(self):
        with open(LOG, "a") as f:
            f.write(json.dumps({"t": int(time.time()), "k": "GET", "v": self.path, "agent": "A" if "Headless" in self.headers.get("User-Agent","") else "B"}) + "\n")
        if self.path.startswith("/dl"):
            return self.send("downloaded-bytes\n", "application/octet-stream", [("Content-Disposition", "attachment; filename=fixture.txt")])
        if self.path.startswith("/second"):
            return self.send("<!doctype html><title>Second page</title><h1>Second page</h1><a href=/>home</a>")
        if self.path.startswith("/unsaved"):
            return self.send("<!doctype html><title>Unsaved</title><textarea id=a style='width:400px;height:100px'></textarea><script>addEventListener('beforeunload',e=>{e.preventDefault();e.returnValue=''})</script>")
        self.send(PAGE)
    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0)); body = self.rfile.read(n).decode()
        rec = json.loads(body); rec["t"] = int(time.time())
        with open(LOG, "a") as f: f.write(json.dumps(rec) + "\n")
        self.send("ok", "text/plain")
http.server.ThreadingHTTPServer(("127.0.0.1", PORT), H).serve_forever()
