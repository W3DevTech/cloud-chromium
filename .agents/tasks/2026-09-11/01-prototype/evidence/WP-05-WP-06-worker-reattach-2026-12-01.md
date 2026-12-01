# I3 and C3 worker acceptance

On December 1, 2026 the approved Linux x86_64 machine ran the authenticated HTTPS/WSS client from public revision 9394b4a plus the updated client (SHA-256 `fed873bc9e7aa00f4368f85e597831aa441310a4ee259f4f71f8eebf16035a73`). The sandboxed fork image was `sha256:493ce6949d62214ac729b59726199216ef6776de49143db0ba8a5d7045c1df96`.

```sh
DOCKER_HOST=unix:///var/run/docker.sock bun infra/worker-image/product-https-smoke.ts cloud-chromium-worker:scoped-token-dec01 /tmp/cloud-chromium-oci-seccomp-v1.64.1.json
```

Expected and observed for I3: the agent could use the scoped credential only for the authorized operation and Space. Removing membership closed its active viewer, and readmitting the same agent did not revive the unexpired credential. Natural expiry and logout were tested independently. The public issuance response contained only the scoped bearer and its public metadata. [Issuance and expiry evidence](WP-05-scoped-worker-credential-2026-12-01.md).

Expected and observed for C3: disconnecting and reconnecting yielded a different stream generation with a JPEG from the same Space, page and runtime. A stale lease epoch failed after takeover, and a credential from the replaced runtime failed against its replacement. The other Space retained its independent account.

Exit status 0. [Nine redacted checks](wp05-worker-credential-scope/product-reattach.log). These results increase I3 from 0.83 to 1 and C3 from 0.80 to 1. The partial-credit total increases from 20.98 to 21.35 out of 25 (85.4%). The packaged macOS client journey has its own acceptance criterion, C4.
