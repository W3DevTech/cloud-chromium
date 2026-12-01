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
