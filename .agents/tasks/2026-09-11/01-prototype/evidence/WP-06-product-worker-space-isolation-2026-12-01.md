# Product HTTPS worker Space isolation and replacement

On December 1, 2026 the approved x86_64 Linux host ran the public checkout
at 32680c1 with the client, fixture and smoke harness changes accompanying
this record. The fork worker image was
`sha256:f98223d687b1807b7f085a5356785c07e67f20aab96d8c83c36986d6bf73469a`.
The worker ran as its non-root image user with Chromium sandboxing enabled.

The owner used the HTTPS product API to open a second Space alongside the
first. Both visited the same cookie origin. The first signed into fixture
account C, the second initially saw no account and then signed into D. The
first still saw C. A second product user was denied permission to stop D.
The owner obtained a worker token and used it successfully before restarting
D. D's new generation rejected the old token with HTTP 409 and
`RUNTIME_REPLACED`. D still saw account D and C still saw account C.

Run from the public root, passing the installed fork image and the Docker
browser seccomp profile described in the worker setup instructions:

```sh
bun infra/worker-image/product-https-smoke.ts IMAGE SECCOMP_PROFILE
```

The command exited 0 with all five checks passing. [Redacted output](wp06-worker-product-https-2026-11-30/two-space-isolation.log).
The first development attempt exceeded a ten-second request timeout. The
next attempt expected 403 for a replaced generation and observed 409.
The final test checks the documented error code and a bounded runtime
startup deadline. Both client and worker ran on Linux for this result.
