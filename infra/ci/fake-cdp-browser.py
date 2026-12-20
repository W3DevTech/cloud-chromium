#!/usr/bin/env python3
"""A stand-in browser for testing smoke-packaged-browser.py without Chromium.

It speaks just enough of the DevTools protocol (HTTP discovery plus a
websocket) for the launcher's checks, and can misbehave on request. Set
FAKE_MODE to one of: ok, p3 and generic (navy shifted by a colour profile), grey (wrong colour), nostart, needs-resources, blank, hang, orphan,
gpucrash, crashlog, dump, homedump, reset (dies and resets the
DevTools sockets during a screenshot), closereset (resets the socket while
quitting normally), exitcode, volume-abort (aborts when started
from under FAKE_VOLUME_ROOT, like the macOS /Volumes crash), translocated-abort
(the same from under FAKE_TRANSLOCATION_ROOT), dies-late (starts and renders
fine, then dies FAKE_DIE_AFTER seconds, default 3, after start, like a GPU
process taking the browser down a moment after the first page).
"""
import base64
import socket
import hashlib
import json
import os
import signal
import socketserver
import struct
import subprocess
import sys
import threading
import time
import urllib.request
import zlib
from http.server import BaseHTTPRequestHandler

MODE = os.environ.get("FAKE_MODE", "ok")
here = os.path.dirname(os.path.abspath(__file__))
profile = next((a.split("=", 1)[1] for a in sys.argv if a.startswith("--user-data-dir=")), None)
url = sys.argv[-1]
children = []


def fake_png(blank, navy=b"\x00\x00\x80"):
    width, height = 800, 600
    rows = b""
    for y in range(height):
        pixel = b"\xff\xff\xff" if blank or y < 60 else navy
        rows += b"\x00" + pixel * width
    def chunk(kind, body):
        crc = zlib.crc32(kind + body) & 0xFFFFFFFF
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", crc)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def spawn_helper(kind):
    child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(1000)", f"--type={kind}",
                              f"--user-data-dir={profile}"], stdin=subprocess.DEVNULL)
    children.append(child)
    return child


def write_default_dump(name):
    """Real Chromium ignores --user-data-dir for crash dumps and writes them
    under the default user data directory of $HOME."""
    directory = os.path.join(os.environ["HOME"], ".config", "chromium", "Crash Reports", "completed")
    os.makedirs(directory, exist_ok=True)
    open(os.path.join(directory, name), "wb").write(b"MDMP")


def reset_connection(sock):
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    sock.close()


def shutdown(code=0):
    for child in children:
        if child.poll() is None:
            child.terminate()
    if MODE == "orphan":
        subprocess.Popen([sys.executable, "-c", "import time; time.sleep(600)", f"--user-data-dir={profile}"],
                         stdin=subprocess.DEVNULL, start_new_session=True)
    os._exit(code)


def probe():
    """What the page's script would have set, learned by really fetching it."""
    base = url
    script = urllib.request.urlopen(base + "probe.js", timeout=5).read().decode()
    urllib.request.urlopen(base, timeout=5).read()
    nonce = script.split("__smokeProbe = '")[1].split("'")[0]
    title = script.split("document.title = '")[1].split("'")[0]
    return nonce, title


def handle(method, params):
    if method == "Runtime.evaluate":
        nonce, title = probe()
        expression = params["expression"]
        value = {"document.title": title, "document.visibilityState": "visible"}.get(expression, nonce)
        return {"result": {"type": "string", "value": value}}
    if method == "Browser.getWindowForTarget":
        return {"windowId": 1, "bounds": {"left": 0, "top": 0, "width": 1000, "height": 700, "windowState": "normal"}}
    if method == "Page.captureScreenshot":
        return {"data": base64.b64encode(fake_png(MODE == "blank", {"p3": b"\x00\x00\x7b", "generic": b"\x00\x00\x6d", "grey": b"\x80\x80\x80"}.get(MODE, b"\x00\x00\x80"))).decode()}
    if method == "SystemInfo.getInfo":
        return {"gpu": {"devices": [{"deviceString": "fake gpu"}], "featureStatus": {}}}
    if method == "Browser.close":
        if MODE != "hang":
            threading.Timer(0.3, shutdown, [7 if MODE == "exitcode" else 0]).start()
        return {}
    return {}


def read_exact(stream, n):
    data = b""
    while len(data) < n:
        chunk = stream.read(n - len(data))
        if not chunk:
            raise EOFError
        data += chunk
    return data


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path == "/json/list":
            body = json.dumps([{"id": "PAGE1", "type": "page", "url": url, "title": "x",
                                "webSocketDebuggerUrl": f"ws://127.0.0.1:{self.server.server_address[1]}/devtools/page/PAGE1"}]).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        accept = base64.b64encode(hashlib.sha1((self.headers["Sec-WebSocket-Key"]
                                                + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        self.wfile.flush()
        try:
            while True:
                b0, b1 = read_exact(self.rfile, 2)
                length = b1 & 0x7F
                if length == 126:
                    length = struct.unpack(">H", read_exact(self.rfile, 2))[0]
                elif length == 127:
                    length = struct.unpack(">Q", read_exact(self.rfile, 8))[0]
                mask = read_exact(self.rfile, 4)
                body = bytes(b ^ mask[i % 4] for i, b in enumerate(read_exact(self.rfile, length)))
                message = json.loads(body)
                if MODE == "reset" and message["method"] == "Page.captureScreenshot":
                    write_default_dump("reset.dmp")
                    reset_connection(self.request)
                    os._exit(139)
                if MODE == "closereset" and message["method"] == "Browser.close":
                    threading.Timer(0.3, shutdown, [0]).start()
                    reset_connection(self.request)
                    return
                reply = json.dumps({"id": message["id"], "result": handle(message["method"], message.get("params", {}))}).encode()
                header = bytes([0x81]) + (bytes([len(reply)]) if len(reply) < 126 else
                                          bytes([126]) + struct.pack(">H", len(reply)) if len(reply) < 65536 else
                                          bytes([127]) + struct.pack(">Q", len(reply)))
                self.wfile.write(header + reply)
                self.wfile.flush()
        except (EOFError, ConnectionError):
            pass


class Server(socketserver.ThreadingMixIn, socketserver.TCPServer):
    daemon_threads = True
    allow_reuse_address = True


def main():
    if MODE == "nostart":
        print("fake browser: cannot start", file=sys.stderr)
        sys.exit(3)
    if MODE == "needs-resources" and not os.path.exists(os.path.join(here, "resources.pak")):
        print("FATAL: Invalid file descriptor to ICU data received (missing resources.pak)", file=sys.stderr)
        sys.exit(134)
    if MODE == "volume-abort" and os.environ.get("FAKE_SELF", "").startswith(os.environ["FAKE_VOLUME_ROOT"]):
        print("FATAL: base::apple::BundleFromPath aborted in Aperitif helper", file=sys.stderr)
        with open(os.path.join(os.environ["FAKE_CRASH_DIR"], f"CloudChromium-{time.time()}.ips"), "w") as report:
            report.write("{}")
        sys.exit(134)
    if MODE == "translocated-abort" and os.environ.get("FAKE_SELF", "").startswith(os.environ["FAKE_TRANSLOCATION_ROOT"]):
        print("FATAL: base::apple::BundleFromPath aborted in Aperitif helper (translocated)", file=sys.stderr)
        with open(os.path.join(os.environ["FAKE_CRASH_DIR"], f"CloudChromium-{time.time()}.ips"), "w") as report:
            report.write("{}")
        sys.exit(134)
    if any(name in os.environ for name in ("CLOUDCHROMIUM_UPDATE_SIGNING_KEY", "GH_TOKEN")):
        print("FATAL: a release secret leaked into the browser environment", file=sys.stderr)
        sys.exit(9)
    server = Server(("127.0.0.1", 0), Handler)
    os.makedirs(profile, exist_ok=True)
    if MODE == "gpucrash":
        spawn_helper("gpu-process")
        time.sleep(1)
        children[0].send_signal(signal.SIGSEGV)
        children[0].wait()
        children.pop(0)
        os.makedirs(os.path.join(profile, "Crashpad", "completed"), exist_ok=True)
        open(os.path.join(profile, "Crashpad", "completed", "gpu.dmp"), "wb").write(b"MDMP")
    with open(os.path.join(profile, "DevToolsActivePort"), "w") as handle:
        handle.write(f"{server.server_address[1]}\n/devtools/browser/FAKE\n")
    threading.Thread(target=server.serve_forever, daemon=True).start()
    spawn_helper("gpu-process")
    spawn_helper("renderer")
    if MODE == "crashlog":
        print("[1:1:ERROR:gpu_process_host.cc] GPU process exited unexpectedly: exit_code=139", file=sys.stderr, flush=True)
    if MODE == "homedump":
        write_default_dump("default-dir.dmp")
    if MODE == "dump":
        os.makedirs(os.path.join(profile, "Crashpad", "completed"), exist_ok=True)
        open(os.path.join(profile, "Crashpad", "completed", "abc.dmp"), "wb").write(b"MDMP")
    if MODE == "dies-late":
        def die():
            print("[1:1:ERROR:gpu_process_host.cc] GPU process exited unexpectedly: exit_code=139", file=sys.stderr, flush=True)
            os._exit(139)
        threading.Timer(float(os.environ.get("FAKE_DIE_AFTER", "3")), die).start()
    signal.signal(signal.SIGTERM, lambda *_: shutdown(0) if MODE != "hang" else None)
    while True:
        time.sleep(1)


main()
