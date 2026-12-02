# Worker credential issuance, expiry and logout

On December 1, 2026 the approved Linux x86_64 host rebuilt the sandboxed OCI
worker from public baseline 4cc68a7 plus the issuance change in this commit.
The resulting image was
`sha256:493ce6949d62214ac729b59726199216ef6776de49143db0ba8a5d7045c1df96`.
The packaged Chromium fork reported 155.0.8052.0.

Review found the issuer was serializing the internal claim that links a
worker credential to its product session. The response now includes an
explicit list of public scope and expiry fields. The product session
credential stays in the server's revocation index. The test checks the
entire response for the parent credential without writing either bearer to
logs.

The HTTPS client obtained an operation-scoped credential through Go Dex
product sign-in, checked its audience, and used it against the named
Space and generation. After the reported lifetime elapsed, the old token
received 403. The same product session obtained and used a fresh token on
the same runtime. Logout then invalidated this fresh token before it could
expire, and closed the live viewer. Earlier checks also denied cross-Space
and wrong-operation use.

```sh
docker --host=unix:///var/run/docker.sock buildx build --load \
  --build-context browser=/tmp/cloud-chromium-fork-worker-20261201 \
  -f infra/worker-image/Dockerfile -t cloud-chromium-worker:scoped-token-dec01 .
bun infra/worker-image/product-https-smoke.ts cloud-chromium-worker:scoped-token-dec01 \
  /tmp/cloud-chromium-oci-seccomp-v1.64.1.json
```

Build and acceptance both exited 0. [Seven redacted checks](wp05-worker-credential-scope/product-https.log).

### Public acceptance failure output

On December 2, the approved Linux host tested the verifier at outer revision `646d9cb` with a generated canary. Forcing a duplicate worker credential or an unexpected guest Space made the original Bun assertion exit 1 and print the value. The revised checks report which invariant failed without serializing the credential or Space record. Injecting the same failures again produced exit 1 in both cases and no canary in stdout or stderr.

The revised `bun infra/worker-image/product-https-client.ts verify` then passed all eight groups over private SSH forwards to the Linux fixture with real Go Dex and pinned TLS, exit 0. This run used the approved Linux host for both endpoints and the regular CLI credential path. TypeScript checking passed. Gitleaks 8.30.1 reported zero findings in the published evidence directory. An independent exact-value check found neither fixture password nor the fixture's native bridge token in the 85 tracked evidence files, this HTTPS verifier log, or the combined network-change and restart log. These checks cover the sampled credentials and artifacts.
