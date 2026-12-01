# Private worker preflight on the approved Linux machine

On December 1, 2026 an Ubuntu x86_64 client connected to a separate Debian 13.8 x86_64 QEMU/KVM VM. The VM used the hosted workflow's pinned cloud image, 2 vCPUs and 2,560 MiB of configured memory. The guest ran Bun 1.4.2, Docker 26.1.5 and the sandboxed Chromium 155.0.8052.0 compatibility fork. Every file in its staged package passed the SHA256SUMS check. The executable SHA-256 was `d82389eab03a3e113c1b83b96a9081c01a52794942d7ee1461017617ad5279a3`. The source was the earlier fork checkout at `865762b814787c735817046177fc5ba300674b8a`. The guest used public outer revision 926f7c4. The external client SHA-256 was `76a920b417259566cf635ba116fdd2fb3f15307c3932409eb22f758261ac6293`.

The test installed the guest dependencies with `infra/ci/install-guest-tools.sh` and started the fork, Go Dex and Caddy with `infra/ci/start-native-login-fixture.sh`. The pinned Caddy image requires the executable name before its run arguments. The approved machine launched its client inside a network namespace with only loopback and guest SSH forwards on ports 19443, 18443 and 18888.

```sh
bun infra/worker-image/product-https-client.ts verify
bash ~/ci-fixture/native-login/restart-control-plane.sh
```

The client expected to authenticate, operate the configured Space, isolate accounts in two worker profiles, fence replaced or revoked credentials and reattach to the surviving page. All eight checks passed, exit 0. The suite also passed inside the guest. The external run used the configured Space and page IDs even after the first run had created another Space. The guest control-plane restart retained the original Space and advanced its runtime generation from 1 to 3, exit 0. [External client results](debian-guest-preflight/external-product.log).

A separate graphical Move to Cloud preflight revealed that opening the spare source tab made it active. The harness now reselects the original before checking its selection. After a control-plane restart, it also opens the persisted destination through the product API. The older Linux build then reached the strict requirement for successful source closure and exited 1. This build predates the fork's conditional-close operation. A passing run with the updated fork and the packaged Mac client is still required.

On December 1 the same approved Ubuntu host also ran the Debian 13.8 guest with QEMU software emulation (`-accel tcg,thread=multi -smp 2 -m 2560`). Starting a fresh sandboxed Chromium worker through the product fixture returned exit 1. Extending the browser discovery deadline beyond two minutes exposed a later DevTools command timeout. A persisted control plane separately reported healthy in three seconds while it had zero browser processes. Neither run completed the eight product checks. A separate headless browser probe that wrote its discovery port in 62 seconds also did not exercise the product. The hardware-accelerated result above remains the successful Linux guest preflight.

The full workflow at revision `d872d5e` supports a native Ubuntu Actions worker paired with the hosted Mac over WireGuard. Both sides use the same private SSH forwards and the same product journey as the VM route. The network-only workflow checks the issuer from the Mac after authenticating the Ubuntu SSH host. A passing network probe covers connectivity. Packaging, native UI and the full product assertions have their own acceptance job.
