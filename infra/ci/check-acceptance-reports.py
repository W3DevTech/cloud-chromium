"""Check the reports scheduled for upload without printing their contents."""
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import sys


CREDENTIAL_FORMAT = re.compile(
    rb"-----BEGIN [A-Z ]*PRIVATE KEY-----|PrivateKey\s*=|"
    rb"(?:gh[pousr]_|github_pat_)[A-Za-z0-9_]{20,}|"
    rb"eyJ[A-Za-z0-9_-]+\.eyJ[A-Za-z0-9_-]+\.[A-Za-z0-9_-]+"
)
REPORTS = (
    "guest-resources.tsv", "mac-linux-journeys.tsv", "native-viewer-latency.json",
    "mac-tested-package.json", "guest-diagnostics.txt", "network-route-proof.tsv",
)


def private_key_lines(path):
    return [line for line in path.read_bytes().splitlines() if len(line) >= 16 and not line.startswith(b"-----")]


def check(data, secrets):
    if CREDENTIAL_FORMAT.search(data) or any(value and value in data for value in secrets):
        raise SystemExit("Credential material detected in acceptance reports. Upload withheld.")


def fixture_fingerprints():
    fixture = Path.home() / "ci-fixture/native-login"
    users = json.loads((fixture / "dex/credentials.json").read_bytes())
    secrets = [user["password"].encode() for user in users]
    secrets.append((fixture / "native-bridge.token").read_bytes().strip())
    token, = [line.split(b"=", 1)[1] for line in (fixture / "server.env").read_bytes().splitlines()
              if line.startswith(b"CLOUD_CHROME_AUTH_TOKEN=")]
    secrets.append(token)
    for path in (fixture / "worker.key", fixture / "dex/issuer.key"):
        secrets.extend(private_key_lines(path))
    if not users or any(len(value) < 16 for value in secrets):
        raise SystemExit("Incomplete worker credential inventory.")
    return sorted({(len(value), sha256(value).hexdigest()) for value in secrets})


def check_fingerprints(data, fingerprints):
    by_length = {}
    if not fingerprints:
        raise SystemExit("Missing worker credential fingerprints.")
    for size, digest in fingerprints:
        by_length.setdefault(size, set()).add(digest)
    # The fixture uses ASCII UUIDs, hexadecimal tokens and base64 PEM lines.
    # Inspect substrings too, including a credential embedded inside another field.
    for field in re.findall(rb"[A-Za-z0-9+/=_-]{16,}", data):
        for size, digests in by_length.items():
            for offset in range(len(field) - size + 1):
                if sha256(field[offset:offset + size]).hexdigest() in digests:
                    raise SystemExit("Worker credential detected in acceptance reports. Upload withheld.")


def stage_reports():
    temp = Path(os.environ["RUNNER_TEMP"])
    reports = {name: (temp / name).read_bytes() for name in REPORTS if (temp / name).is_file()}
    data = b"\n".join(reports.values())
    tunnel = temp / "cloud-chromium-guest"
    secrets = []
    for path in (tunnel / "ccworker.conf", tunnel / "ccworker-alt.conf"):
        if path.is_file():
            secrets.extend(re.findall(rb"^PrivateKey\s*=\s*(\S+)", path.read_bytes(), re.M))
    if (tunnel / "client-key").is_file():
        secrets.extend(private_key_lines(tunnel / "client-key"))
    check(data, secrets)
    fingerprints = temp / "worker-credential-fingerprints.json"
    if fingerprints.exists():
        check_fingerprints(data, json.loads(fingerprints.read_bytes()))
    staged = temp / "checked-acceptance-reports"
    staged.mkdir(mode=0o700)
    for name, content in reports.items():
        (staged / name).write_bytes(content)
    print(f"Checked {len(reports)} acceptance report(s) for upload.")


if __name__ == "__main__":
    if sys.argv[1:] == ["--fixture-fingerprints"]:
        print(json.dumps(fixture_fingerprints()))
    elif not sys.argv[1:]:
        stage_reports()
    else:
        raise SystemExit(2)
