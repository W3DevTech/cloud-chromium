#!/usr/bin/env python3
"""Open an unpacked, shipped CloudChromium package and prove it really works.

One launcher for Linux (under xvfb) and macOS. It starts the browser the way a
user would (windowed, GPU enabled, empty profile), loads a local page and
confirms over DevTools that the page rendered: the DOM ran its script, a
subresource arrived over HTTP and a real compositor screenshot shows the page's
colours. It then quits the browser normally and waits, with a bound on every
step, for the main process and every helper to exit. It fails on leftover
processes, a non-zero exit status, crash reports created during the run, and
GPU process crashes or restarts.

Exit status 0 means every check passed, 1 means a check failed (the JSON report
lists them). Every wait is bounded; the launcher never hangs.

Usage:
  smoke-packaged-browser.py --exe PATH --root DIR [--xvfb] [--no-sandbox] [--dwell SECONDS]
      [--report FILE] [--save-crashes DIR] [--crash-dir DIR ...] [--label NAME]
"""
import argparse
import base64
import http.server
import json
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
import zlib

NAVY = (0, 0, 128)
NONCE = "cc-smoke-7f3a"
TITLE = "cloud-chromium-package-smoke-" + NONCE
PAGE = """<!doctype html><html><head><meta charset="utf-8"><title>loading</title>
<style>html,body{margin:0;height:100%}body{background:rgb(0,0,128);color:#fff}
h1{margin:0;padding:20px;font:700 56px sans-serif;color:#fff}</style></head>
<body><h1>Cloud Chromium package smoke</h1>
<script src="/probe.js"></script></body></html>"""
PROBE_JS = f"window.__smokeProbe = '{NONCE}'; document.title = '{TITLE}';"
# Output the browser prints when a helper dies or the GPU process gives up.
CRASH_LOG = re.compile(
    r"GPU process (exited unexpectedly|crashed|isn't usable)|exited unexpectedly"
    r"|Received signal \d+|\[FATAL|Check failed|Fatal error in|Aperitif.*(abort|crash)",
    re.I)
SECRET_NAME = re.compile(r"TOKEN|SECRET|PASSWORD|CREDENTIAL|PRIVATE|SIGNING|_KEY", re.I)
CRASH_SUFFIXES = (".dmp", ".ips", ".crash", ".diag")


class Failure(Exception):
    pass


# ---------------------------------------------------------------- websocket
class WebSocket:
    """Just enough of RFC 6455 to talk to the DevTools endpoint."""

    def __init__(self, port, path, timeout):
        try:
            self._connect(port, path, timeout)
        except OSError as error:
            raise Failure(f"DevTools connection failed: {error!r}")

    def _connect(self, port, path, timeout):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.sock.settimeout(timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall((f"GET {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n"
                           f"Upgrade: websocket\r\nConnection: Upgrade\r\n"
                           f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        head = b""
        while b"\r\n\r\n" not in head:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise Failure("DevTools closed the websocket handshake")
            head += chunk
        head, _, self.buf = head.partition(b"\r\n\r\n")
        if b" 101 " not in head.split(b"\r\n")[0]:
            raise Failure("DevTools refused the websocket: " + head.split(b"\r\n")[0].decode(errors="replace"))
        self.next_id = 0

    def _read(self, n):
        while len(self.buf) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise Failure("DevTools websocket closed")
            self.buf += chunk
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def send(self, text):
        data = text.encode()
        header = bytes([0x81])
        if len(data) < 126:
            header += bytes([0x80 | len(data)])
        elif len(data) < 65536:
            header += bytes([0x80 | 126]) + struct.pack(">H", len(data))
        else:
            header += bytes([0x80 | 127]) + struct.pack(">Q", len(data))
        mask = os.urandom(4)
        self.sock.sendall(header + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def recv(self):
        message = b""
        while True:
            b0, b1 = self._read(2)
            length = b1 & 0x7F
            if length == 126:
                length = struct.unpack(">H", self._read(2))[0]
            elif length == 127:
                length = struct.unpack(">Q", self._read(8))[0]
            payload = self._read(length)
            opcode = b0 & 0x0F
            if opcode == 8:
                raise Failure("DevTools websocket closed")
            if opcode in (9, 10):
                continue
            message += payload
            if b0 & 0x80:
                return message.decode()

    def call(self, method, params=None, timeout=30):
        # A browser that crashes resets its sockets: that is a failed check,
        # not an exception that skips the launcher's cleanup and report.
        try:
            return self._call(method, params, timeout)
        except socket.timeout:
            raise Failure(f"{method} timed out after {timeout}s")
        except OSError as error:
            raise Failure(f"{method}: the DevTools connection broke ({error!r}); the browser probably crashed")
        except (ValueError, KeyError, struct.error, zlib.error) as error:
            raise Failure(f"{method}: unreadable DevTools reply ({error!r})")

    def _call(self, method, params, timeout):
        self.next_id += 1
        wanted = self.next_id
        self.send(json.dumps({"id": wanted, "method": method, "params": params or {}}))
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise Failure(f"{method} timed out after {timeout}s")
            self.sock.settimeout(remaining)
            reply = json.loads(self.recv())
            if reply.get("id") == wanted:
                if "error" in reply:
                    raise Failure(f"{method} failed: {reply['error']}")
                return reply.get("result", {})

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


# ---------------------------------------------------------------- PNG
def decode_png(data):
    """Return (width, height, rows, channels) for an 8-bit RGB/RGBA PNG."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise Failure("screenshot is not a PNG")
    pos, idat, header = 8, b"", None
    while pos + 8 <= len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat += body
    if header is None:
        raise Failure("screenshot PNG has no header")
    width, height, depth, color, _, _, interlace = header
    channels = {2: 3, 6: 4}.get(color)
    if depth != 8 or channels is None or interlace:
        raise Failure(f"unsupported screenshot PNG format {header}")
    raw = zlib.decompress(idat)
    stride = width * channels
    rows, prev = [], bytearray(stride)
    for y in range(height):
        base = y * (stride + 1)
        ftype, line = raw[base], bytearray(raw[base + 1:base + 1 + stride])
        for i in range(stride):
            a = line[i - channels] if i >= channels else 0
            b = prev[i]
            c = prev[i - channels] if i >= channels else 0
            if ftype == 1:
                line[i] = (line[i] + a) & 255
            elif ftype == 2:
                line[i] = (line[i] + b) & 255
            elif ftype == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif ftype == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    return width, height, rows, channels


def is_navy(pixel):
    """Navy as rendered under any plausible colour profile.

    The page is rgb(0,0,128). sRGB gives exactly that; Display P3 and generic
    RGB shift it to about (0,0,123) and (0,0,109). Accept low red and green
    with blue roughly 90-150, so a healthy browser is not failed by the
    runner's display profile while white, black and grey still are not navy.
    """
    r, g, b = pixel
    return r <= 30 and g <= 30 and 90 <= b <= 150


def check_rendering(png_bytes):
    """The page is navy, with a white heading in its top 110 pixels."""
    width, height, rows, channels = decode_png(png_bytes)
    if width < 400 or height < 300:
        raise Failure(f"screenshot is only {width}x{height}")
    navy = white = sampled = 0
    for y in range(height):
        row = rows[y]
        for x in range(0, width * channels, channels * 4):
            pixel = tuple(row[x:x + 3])
            sampled += 1
            if is_navy(pixel):
                navy += 1
            elif y < 110 and min(pixel) >= 235:
                white += 1
    if navy < sampled * 0.5:
        raise Failure(f"page background not rendered: {navy} navy samples of {sampled}")
    if white < 5:
        raise Failure(f"page heading not rendered: {white} white samples")
    return {"width": width, "height": height, "navySamples": navy, "whiteSamples": white}


# ---------------------------------------------------------------- processes
def process_table():
    out = subprocess.run(["ps", "-axww", "-o", "pid=,ppid=,command="], capture_output=True, text=True).stdout
    table = {}
    for line in out.splitlines():
        parts = line.split(None, 2)
        if len(parts) == 3 and parts[0].isdigit() and parts[1].isdigit():
            table[int(parts[0])] = (int(parts[1]), parts[2])
    return table


def package_processes(needles):
    """Running processes whose command line mentions the package or its profile."""
    table = process_table()
    skip, pid = {os.getpid()}, os.getpid()
    while pid in table and table[pid][0] not in skip:
        pid = table[pid][0]
        skip.add(pid)
    return {pid: cmd for pid, (_, cmd) in table.items()
            if pid not in skip and any(n in cmd for n in needles)}


class Watcher(threading.Thread):
    """Records every GPU process pid seen while the browser runs."""

    def __init__(self, needles):
        super().__init__(daemon=True)
        self.needles, self.gpu_pids, self.stop = needles, set(), threading.Event()

    def run(self):
        while not self.stop.is_set():
            for pid, cmd in package_processes(self.needles).items():
                if "--type=gpu-process" in cmd:
                    self.gpu_pids.add(pid)
            self.stop.wait(0.25)


def kill_all(pids, sig):
    for pid in pids:
        try:
            os.kill(pid, sig)
        except (ProcessLookupError, PermissionError):
            pass


def crash_files(dirs, names):
    found = {}
    for directory in dirs:
        if not os.path.isdir(directory):
            continue
        shared = "DiagnosticReports" in directory
        for base, _, files in os.walk(directory):
            for name in files:
                if not name.endswith(CRASH_SUFFIXES):
                    continue
                # macOS keeps every app's reports in one folder.
                if shared and not any(n.lower() in name.lower() for n in names):
                    continue
                path = os.path.join(base, name)
                try:
                    found[path] = os.stat(path).st_mtime
                except OSError:
                    pass
    return found


# ---------------------------------------------------------------- page server
class PageHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        body, kind = {"/": (PAGE, "text/html"), "/probe.js": (PROBE_JS, "text/javascript")}.get(
            self.path, (None, None))
        if body is None:
            self.send_error(404)
            return
        data = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", kind + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def wait_until(predicate, timeout, interval=0.2):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(interval)
    return None


def run(opts):
    report = {"label": opts.label, "exe": opts.exe, "checks": {}, "failures": []}
    work = tempfile.mkdtemp(prefix="cc-smoke-")
    profile = os.path.join(work, "profile")
    os.makedirs(profile)
    log_path = os.path.join(work, "browser.log")
    report["profile"], report["browserLog"] = profile, log_path
    # Chromium ignores --user-data-dir for crash dumps: crashpad's database is
    # always under the DEFAULT user data directory (chrome_paths.cc,
    # DIR_CRASH_DUMPS). So the browser gets a fresh HOME and XDG dirs (where
    # that works) and the default directories of the home it uses are scanned.
    fresh_home = (not opts.real_home) and sys.platform != "darwin" or opts.fresh_home
    home = os.path.join(work, "home")
    env_home = home if fresh_home else os.path.expanduser("~")
    if fresh_home:
        os.makedirs(home)
    report["home"] = env_home
    needles = sorted({os.path.realpath(opts.root), os.path.abspath(opts.root), profile}
                     | ({home} if fresh_home else set()))
    crash_dirs = [os.path.join(profile, d) for d in ("Crashpad", "Crash Reports")]
    if fresh_home:
        crash_dirs.append(home)
    else:
        crash_dirs += [os.path.join(env_home, "Library", "Application Support", n) for n in ("CloudChromium", "Chromium")]
        crash_dirs += [os.path.join(env_home, ".config", n) for n in ("CloudChromium", "chromium")]
    crash_dirs += list(opts.crash_dir)
    crash_names = ["CloudChromium", "Chromium", os.path.basename(opts.exe)]

    def fail(message):
        report["failures"].append(message)
        print("FAIL:", message, file=sys.stderr)

    # A wrapper's watchdog stops this launcher with SIGTERM. The browser lives in
    # its own session, so without this it would be left running into later steps.
    # The signal becomes a failure of the run; the cleanup below then stops the
    # browser, its helpers and the leftovers, and the report is still written.
    in_run = [True]

    def on_signal(signum, _frame):
        if in_run[0]:
            raise Failure(f"interrupted by signal {signum}")

    for signum in (signal.SIGTERM, signal.SIGINT):
        signal.signal(signum, on_signal)

    before = crash_files(crash_dirs, crash_names)
    started_at = time.time()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), PageHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_address[1]}/"

    args = [opts.exe, f"--user-data-dir={profile}", "--remote-debugging-port=0",
            "--no-first-run", "--no-default-browser-check", "--window-size=1000,700",
            "--enable-logging=stderr", "--password-store=basic", "--use-mock-keychain",
            # A windowed screenshot follows the display's colour profile; Macs
            # often use Display P3 or generic RGB, which shifts navy. Pin sRGB.
            "--force-color-profile=srgb",
            "--disable-background-networking", "--disable-component-update", "--no-service-autorun"]
    if opts.no_sandbox:
        args += ["--no-sandbox", "--disable-dev-shm-usage"]
    args += opts.extra_arg + [url]
    # The GPU stays on: v2026-12-17 crashed in the GPU process, which a
    # --disable-gpu smoke test never exercises.
    report["gpuEnabled"] = not any(a.startswith("--disable-gpu") for a in args)
    log = open(log_path, "wb")
    watcher = Watcher(needles)
    proc = None
    try:
        try:
            # The browser under test never sees release secrets that the job holds.
            env = {k: v for k, v in os.environ.items() if not SECRET_NAME.search(k)}
            if fresh_home:
                env.update(HOME=home, XDG_CONFIG_HOME=home + "/.config", XDG_CACHE_HOME=home + "/.cache",
                           XDG_DATA_HOME=home + "/.local/share", XDG_STATE_HOME=home + "/.local/state")
            proc = subprocess.Popen(args, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                    start_new_session=True, env=env)
        except OSError as error:
            raise Failure(f"browser could not be started: {error}")
        watcher.start()

        def ready():
            if proc.poll() is not None:
                raise Failure(f"browser exited with status {proc.returncode} before DevTools was ready")
            try:
                lines = open(os.path.join(profile, "DevToolsActivePort")).read().split("\n")
                return int(lines[0]), lines[1]
            except (OSError, ValueError, IndexError):
                return None
        found = wait_until(ready, opts.start_timeout)
        if not found:
            raise Failure(f"DevTools was not ready after {opts.start_timeout}s")
        port, browser_path = found
        report["checks"]["started"] = True

        def page_target():
            if proc.poll() is not None:
                raise Failure(f"browser exited with status {proc.returncode} while the page loaded")
            try:
                targets = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json/list", timeout=5))
            except (OSError, ValueError):
                return None
            return next((t for t in targets if t.get("type") == "page" and t.get("url", "").startswith(url)), None)
        target = wait_until(page_target, opts.start_timeout)
        if not target:
            raise Failure("the page target never appeared")
        page = WebSocket(port, "/devtools/page/" + target["id"], opts.step_timeout)
        browser = WebSocket(port, browser_path, opts.step_timeout)

        def evaluate(expression):
            result = page.call("Runtime.evaluate", {"expression": expression, "returnByValue": True},
                               timeout=opts.step_timeout)
            return result.get("result", {}).get("value")
        loaded = wait_until(lambda: evaluate("document.readyState === 'complete' && window.__smokeProbe") == NONCE,
                            opts.step_timeout)
        if not loaded:
            raise Failure("the page did not finish loading and run its script")
        title = evaluate("document.title")
        if title != TITLE:
            raise Failure(f"page title is {title!r}, expected the script-set {TITLE!r}")
        report["checks"]["pageLoaded"] = True
        report["visibility"] = evaluate("document.visibilityState")

        bounds = browser.call("Browser.getWindowForTarget", {"targetId": target["id"]},
                              timeout=opts.step_timeout).get("bounds", {})
        report["window"] = bounds
        if bounds.get("width", 0) < 100 or bounds.get("height", 0) < 100:
            raise Failure(f"browser window is not a real window: {bounds}")
        shot = page.call("Page.captureScreenshot", {"format": "png"}, timeout=opts.step_timeout)
        report["rendering"] = check_rendering(base64.b64decode(shot["data"]))
        report["checks"]["rendered"] = True
        try:
            gpu = browser.call("SystemInfo.getInfo", timeout=opts.step_timeout).get("gpu", {})
            report["gpu"] = {"devices": [d.get("deviceString") or d.get("vendorString") for d in gpu.get("devices", [])],
                             "features": gpu.get("featureStatus", {})}
        except Failure as error:
            report["gpu"] = {"unavailable": str(error)}

        # Stay up: a GPU or helper that dies a moment after the first page is
        # the v2026-12-17 failure, which a check that quits at once never sees.
        if opts.dwell > 0:
            stay_up(opts, proc, page, evaluate)
            report["checks"]["stayedUp"] = opts.dwell

        # A normal quit, the way closing the last window would.
        try:
            browser.call("Browser.close", timeout=10)
        except Failure:
            pass
        browser.close()
        page.close()
        report["checks"]["quitRequested"] = True
    except Failure as error:
        fail(str(error))
    except Exception as error:  # never skip the cleanup and the report
        import traceback
        traceback.print_exc()
        fail(f"unexpected {type(error).__name__}: {error}")
    finally:
        in_run[0] = False
        server.shutdown()

    # Each stage is guarded on its own so that one unexpected error cannot
    # skip process cleanup, crash-report saving or the JSON report.
    stages = (lambda: cleanup(opts, report, proc, needles, fail),
              lambda: analyse(opts, report, watcher, log, log_path, crash_dirs, crash_names, before, started_at, fail))
    for stage in stages:
        try:
            stage()
        except Exception as error:
            import traceback
            traceback.print_exc()
            fail(f"unexpected {type(error).__name__} while finishing: {error}")
    watcher.stop.set()
    return conclude(opts, report, work, log_path)


def stay_up(opts, proc, page, evaluate):
    """Keep the browser running for opts.dwell seconds and fail if it dies or stops answering."""
    deadline = time.monotonic() + opts.dwell
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise Failure(f"browser exited with status {proc.returncode} during the {opts.dwell:g}s stay-up window")
        try:
            alive = evaluate("document.readyState === 'complete' && window.__smokeProbe") == NONCE
            problem = "the page stopped answering during the stay-up window"
        except Failure as error:
            # A dying browser resets its DevTools sockets before its exit status is visible.
            wait_until(lambda: proc.poll() is not None, 3)
            alive, problem = False, f"the DevTools connection broke during the stay-up window ({error})"
        if proc.poll() is not None:
            raise Failure(f"browser exited with status {proc.returncode} during the {opts.dwell:g}s stay-up window")
        if not alive:
            raise Failure(problem)
        time.sleep(min(1.0, max(0.05, deadline - time.monotonic())))
    if proc.poll() is not None:
        raise Failure(f"browser exited with status {proc.returncode} at the end of the {opts.dwell:g}s stay-up window")


def cleanup(opts, report, proc, needles, fail):
    if proc is not None:
        if not report["failures"]:
            deadline = time.monotonic() + opts.exit_timeout
            while proc.poll() is None and time.monotonic() < deadline:
                time.sleep(0.2)
            if proc.poll() is None:
                fail(f"the browser did not exit within {opts.exit_timeout:g}s of a normal quit")
            elif proc.returncode != 0:
                fail(f"the browser exited with status {proc.returncode} after a normal quit")
            # Every helper must follow the main process out.
            wait_until(lambda: not package_processes(needles), opts.exit_timeout)
        else:
            # A crashed browser may still be dying and its crash handler still
            # writing the dump: give both a short, bounded moment.
            wait_until(lambda: proc.poll() is not None and not package_processes(needles), min(opts.exit_timeout, 5))
        report["exitStatus"] = proc.poll()
        leftovers = package_processes(needles)
        if leftovers:
            fail("processes still running after quit: " + "; ".join(f"{p} {c[:120]}" for p, c in leftovers.items()))
            kill_all(leftovers, signal.SIGTERM)
            time.sleep(1)
            kill_all(package_processes(needles), signal.SIGKILL)
        if proc.poll() is None:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except (ProcessLookupError, PermissionError):
                pass
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                pass


def analyse(opts, report, watcher, log, log_path, crash_dirs, crash_names, before, started_at, fail):
    watcher.stop.set()
    log.close()
    report["gpuProcessIds"] = sorted(watcher.gpu_pids)
    if len(watcher.gpu_pids) > opts.max_gpu_processes:
        fail(f"the GPU process was started {len(watcher.gpu_pids)} times (expected at most "
             f"{opts.max_gpu_processes}); it crashed and restarted")
    text = open(log_path, errors="replace").read()
    bad = sorted({m.group(0) for m in CRASH_LOG.finditer(text)})
    if bad:
        fail("browser log reports crashes: " + ", ".join(bad))
    if opts.crash_settle:
        time.sleep(opts.crash_settle)
    after = crash_files(crash_dirs, crash_names)
    new = sorted(p for p, mtime in after.items() if p not in before and mtime >= started_at - 2)
    report["crashReports"] = new
    if new:
        fail("crash reports were created during the test: " + ", ".join(new))
    if opts.save_crashes and (new or report["failures"]):
        os.makedirs(opts.save_crashes, exist_ok=True)
        for path in new:
            shutil.copy2(path, os.path.join(opts.save_crashes, f"{opts.label}-{os.path.basename(path)}"))
        shutil.copy2(log_path, os.path.join(opts.save_crashes, f"{opts.label}-browser.log"))


def conclude(opts, report, work, log_path):
    report["passed"] = not report["failures"]
    if opts.report:
        with open(opts.report, "w") as handle:
            json.dump(report, handle, indent=2)
    summary = {k: report.get(k) for k in ("label", "passed", "failures", "rendering", "gpu", "gpuProcessIds", "exitStatus")}
    print(json.dumps(summary, indent=2))
    if report["passed"]:
        shutil.rmtree(work, ignore_errors=True)
    else:
        print("kept the failed run's profile and log in", work, file=sys.stderr)
    return 0 if report["passed"] else 1


def main():
    cli = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_argument("--exe", required=True, help="the packaged browser executable")
    cli.add_argument("--root", required=True, help="the unpacked package; any process whose command mentions it counts as ours")
    cli.add_argument("--label", default="package")
    cli.add_argument("--report", help="write the JSON report here")
    cli.add_argument("--save-crashes", help="copy new crash reports (and the log on failure) here")
    cli.add_argument("--crash-dir", action="append", default=[], help="extra directory that receives crash reports")
    cli.add_argument("--crash-settle", type=float, default=0, help="seconds to wait for late crash reports")
    cli.add_argument("--real-home", action="store_true", help="do not give the browser a fresh HOME (default on macOS)")
    cli.add_argument("--fresh-home", action="store_true", help="give the browser a fresh HOME even on macOS")
    cli.add_argument("--no-sandbox", action="store_true", help="CI runners cannot always create the Linux sandbox")
    cli.add_argument("--xvfb", action="store_true", help="re-run under xvfb-run with a 24-bit screen")
    cli.add_argument("--extra-arg", action="append", default=[])
    cli.add_argument("--dwell", type=float, default=0,
                     help="after the page rendered, keep the browser running this many seconds and fail if it dies (0: quit at once)")
    cli.add_argument("--max-gpu-processes", type=int, default=1)
    cli.add_argument("--start-timeout", type=float, default=60)
    cli.add_argument("--step-timeout", type=float, default=30)
    cli.add_argument("--exit-timeout", type=float, default=30)
    opts = cli.parse_args()
    if not os.path.isfile(opts.exe) or not os.access(opts.exe, os.X_OK):
        print(f"FAIL: {opts.exe} is not an executable file", file=sys.stderr)
        return 1
    if opts.xvfb and "CC_SMOKE_UNDER_XVFB" not in os.environ:
        env = dict(os.environ, CC_SMOKE_UNDER_XVFB="1")
        command = ["xvfb-run", "-a", "-s", "-screen 0 1280x900x24", sys.executable, "-I", os.path.abspath(__file__)]
        command += [a for a in sys.argv[1:] if a != "--xvfb"]
        return subprocess.call(command, env=env)
    return run(opts)


if __name__ == "__main__":
    sys.exit(main())
