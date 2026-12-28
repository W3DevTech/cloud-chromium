"""One phone per process. Stop the foreground process to revoke access."""
import argparse
import base64
import hashlib
import http.client
import http.server
import ipaddress
import json
import re
import secrets
import socket
import ssl
import subprocess
import threading
import time
from urllib.parse import urlsplit

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec


def desktop(path, key, command):
    conn = http.client.HTTPConnection("localhost", timeout=5)
    try:
        conn.sock = socket.socket(socket.AF_UNIX)
        conn.sock.settimeout(5)
        conn.sock.connect(path)
        conn.request("POST", "/local/v1/mobile", json.dumps(command), {
            "Content-Type": "application/json", "Authorization": "Bearer " + key,
            "Connection": "close",
        })
        response = conn.getresponse()
        if response.status != 200:
            raise ValueError()
        return json.loads(response.read())
    finally:
        conn.close()


class Phone:
    def __init__(self, desktop_call, launch):
        self.desktop = desktop_call
        self.launch = launch
        self.invite = secrets.token_hex(24)
        self.until = time.monotonic() + 300
        self.token = None
        self.public = None
        self.pending = {}
        self.used = set()

    def handle(self, auth, body):
        now = time.monotonic()
        if now >= self.until:
            raise ValueError()
        op = body["op"]
        if op == "pair" and self.invite and secrets.compare_digest(auth, self.invite):
            key = body.get("key")
            if key:
                self.public = ec.EllipticCurvePublicKey.from_encoded_point(
                    ec.SECP256R1(), base64.b64decode(key, validate=True))
            self.token = secrets.token_hex(32)
            self.invite = None
            self.until = now + 30 * 86400
            return {"token": self.token}
        if not self.token or not secrets.compare_digest(auth, self.token):
            raise ValueError()
        if op == "forget":
            self.token = None
            self.pending.clear()
            return {}
        if op == "status":
            state = self.desktop({"op": "status"})
            self.pending.clear()
            for ask in state["asks"]:
                ident = ask["id"]
                if self.public and ident not in self.used:
                    challenge = "mobile-v1." + ident + "." + secrets.token_hex(32)
                    self.pending[ident] = (challenge, now + 90)
                    ask["challenge"] = challenge
            return state
        if op == "send":
            url = body["url"]
            parsed = urlsplit(url)
            if (len(url) > 8192 or not url.startswith(("https://", "http://"))
                    or not parsed.hostname or parsed.username is not None
                    or "\\" in url or any(ord(c) < 33 or ord(c) == 127 for c in url)):
                raise ValueError()
            self.desktop({"op": "status"})
            self.launch(url)
            return {}
        ident = body["id"]
        if op == "allow":
            challenge, expiry = self.pending.pop(ident)
            if now >= expiry or ident in self.used:
                raise ValueError()
            self.public.verify(base64.b64decode(body["proof"], validate=True),
                               challenge.encode(), ec.ECDSA(hashes.SHA256()))
            self.used.add(ident)
        elif op not in ("stop", "deny"):
            raise ValueError()
        return self.desktop({"op": op, "id": ident})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("socket")
    parser.add_argument("browser")
    parser.add_argument("--user-data-dir")
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    args = parser.parse_args()
    node = json.loads(subprocess.check_output(["tailscale", "status", "--json"]))["Self"]
    host = node["DNSName"].rstrip(".")
    ip = next(addr for addr in node["TailscaleIPs"]
              if ipaddress.ip_address(addr) in ipaddress.ip_network("100.64.0.0/10"))
    if not re.fullmatch(r"[a-z0-9-]+[.][a-z0-9-]+[.]ts[.]net", host):
        parser.error("Expected a Tailscale DNS name")
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(args.cert, args.key)
    capability = secrets.token_hex(32)
    command = [args.browser]
    if args.user_data_dir:
        command.append("--user-data-dir=" + args.user_data_dir)
    phone = Phone(lambda body: desktop(args.socket, capability, body),
                  lambda url: subprocess.run(command + [url], check=True, timeout=7,
                                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    lock = threading.Lock()

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            try:
                size = int(self.headers["Content-Length"])
                auth = self.headers["Authorization"]
                if (self.path != "/mobile/v1" or not 0 < size <= 16384
                        or self.headers.get("Origin") or not auth.startswith("Bearer ")
                        or self.headers.get_content_type() != "application/json"):
                    raise ValueError()
                data = json.loads(self.rfile.read(size))
                with lock:
                    result = json.dumps(phone.handle(auth[7:], data)).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(result)))
                self.end_headers()
                self.wfile.write(result)
            except Exception:
                self.send_error(403)

    class Server(http.server.ThreadingHTTPServer):
        def get_request(self):
            raw, address = super().get_request()
            raw.settimeout(10)
            return context.wrap_socket(raw, server_side=True, do_handshake_on_connect=False), address

    with Server((ip, 7844), Handler) as server:
        print("Restart your browser with CLOUDCHROMIUM_MOBILE_SHA256=" +
              hashlib.sha256(capability.encode()).hexdigest())
        print(f"Private invitation (5 minutes)  cloudchromium-mobile:{host}#{phone.invite}", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    main()
