# Hosted Mac to native Linux connectivity

On December 1, 2026 the public workflow completed at `7e60a63c3b4d5fca7afbf153764683e20013c034`. The two GitHub Actions jobs ran on macOS 26 Intel in Azure westus and Ubuntu 24.04 x86_64 in Azure eastus2. Both peers connected outbound to the time-limited WireGuard relay on the approved Linux machine. The GitHub runner setup records provide the two locations. [Workflow run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46758574540) · [Mac placement](mac.json) · [Linux placement](worker.json).

The Linux job started the pinned Go Dex container and listener on loopback. The Mac expected to verify the Ubuntu SSH host key, authenticate with its ephemeral private key, forward the issuer port and validate the issuer’s TLS certificate. The discovery document had to contain the exact configured issuer. The workflow invoked the following checks and both jobs exited 0.

```sh
bash infra/ci/start-worker-tunnel.sh mac
# Using the SSH config produced above, fetch the fixture CA and forward the issuer port.
curl --fail --cacert "$RUNNER_TEMP/issuer.crt" "$issuer/.well-known/openid-configuration" |
  jq -e --arg issuer "$issuer" '.issuer == $issuer'
ssh -F "$config" linux-worker 'uname -sm && touch "$HOME/mac-network-verified"'
```

The Mac reported a successful pinned SSH connection, TLS discovery returned true, and the worker reported Linux x86_64. The worker observed the completion marker. The earlier Apple Silicon pilot established WireGuard handshakes but did not complete SSH before cancellation. In an isolated Debian container with a locked fixture account, the earlier sshd configuration rejected a valid key (exit 255). With PAM account checks and public-key-only authentication the same key succeeded (exit 0). The complete product journey including packaged browser sign-in, window switching, transfer and recovery has separate acceptance criteria.

## Apple Silicon repeat

At `d194a85e076047d7ef5f2dfbd4b7ad9ffc77130e` the macOS 26 Apple Silicon job acquired a runner in MacCloud westus, and the Ubuntu 24.04 worker ran in Azure westus3. Both jobs succeeded on December 1, 2026. The same three checks above passed. The pinned SSH connection succeeded at 22:40:35 UTC, TLS issuer discovery returned true at 22:40:44, and the remote kernel reported Linux x86_64 at 22:40:47. The Ubuntu job observed the marker. The operator’s exit handler removed both temporary peer secrets after the run. [Apple Silicon run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46762123088) · [Mac placement](arm64-mac.json) · [Ubuntu placement](arm64-worker.json).

The preceding attempt received GitHub’s annotation that its hosted Mac job could not acquire a runner after multiple attempts. No product assertion ran in that attempt. Its relay and both peer secrets were removed before the successful retry. [Capacity-limited attempt](https://github.com/W3DevTech/cloud-chromium/actions/runs/46759002012).

## Apple Silicon sign-in through the native worker tunnel

On December 2, 2026, revision `edf9ce7dd38bed6234a3ab4837dd2b12aa034a37` ran the native network workflow on GitHub-hosted macOS 26 Apple Silicon and Ubuntu 24.04 x86_64. The Ubuntu job started a fresh Go Dex issuer on loopback. The Mac established pinned SSH over WireGuard at 12:08:39 UTC and verified the issuer's discovery document through a local port forward. Both hosts independently invoked `bun services/auth-server/fixture-owner.ts` with that issuer and the disposable fixture account. Each client completed the PKCE flow and revoked its session. The Mac required a nonempty subject and compared the two identifiers with `cmp -s`, which returned 0 at 12:09:10 UTC. The Linux peer received the completion marker. Both jobs succeeded. After the run, the approved relay host removed the temporary container and both GitHub environment secrets. This exercises the identity client through the private network. The packaged browser UI has its own acceptance run. [Hosted run and job logs](https://github.com/W3DevTech/cloud-chromium/actions/runs/46878007549).

## Worker resource measurement validation

On the approved Ubuntu x86_64 host, the product control plane started the existing Chromium 155.0.8052.0 fork package from a fresh profile. On December 1, 2026 the revised `infra/ci/worker-resource-sample.sh` counted 10 Chrome processes descended from that service, with a summed RSS of 4,075,692 KiB. Passing the PID file of a separate process while those same Chrome processes were running returned zero processes and zero RSS. Both commands exited 0. RSS sums can count shared pages more than once. Total/available memory and used root disk are host-wide.

The acceptance job requires a positive worker Chrome count at the beginning and end of the journey, and allows temporary zero counts during the intentional restart. The two observed samples passed the positive check and failed checks simulating a missing worker at either endpoint, as expected. These local measurements verify attribution only. The test binary SHA-256 was `d82389eab03a3e113c1b83b96a9081c01a52794942d7ee1461017617ad5279a3`; root on this test host required the development no-sandbox option. The hosted acceptance worker runs as its unprivileged user with Chromium sandboxing enabled and records its own samples.

### Warm reconnect after gateway loss

On December 1, 2026 UTC, the approved Linux x86_64 machine exercised the same gateway interruption used by the hosted test. A disposable Bun WebSocket backend sent a per-process identity over local TLS through the pinned Caddy image. After the first message, `docker restart --time 1 <fixture-gateway>` closed the existing socket. A new certificate-verified WebSocket handshake returned the original backend identity. The probe exited 0 and removed its temporary gateway and fixture files. This verifies the fault injection on Linux.

The hosted test now interrupts only the fixture gateway while the viewer is connected. It requires the fork to show the disconnected state, accept the original session after gateway recovery, and restore the same Space, page and runtime with a new WebSocket handshake. It measures the time from the Reconnect click to visible pixels and the restored fixture title. Packaged Mac results are pending.

## Worker first launch and restart with native registration

On December 2, 2026 the approved Linux host ran the worker fixture in a disposable Debian 13.8 x86_64 KVM guest. The fixture and observer correspond to outer revision `cbc2c69`. The unprivileged guest user ran Bun 1.4.2 and Chromium 155.0.8052.0 with sandboxing enabled. The packaged binary SHA-256 was `ecf77577bb68fa60c90d59299fd3bd551aafc98b3302a5f0997f1b3f17a766ca`. The package manifest verified successfully. This was the existing Linux package.

The initial provisioning attempt omitted the root `SKILL.md` from the copied checkout. The control process exited 1 reading that file. Supplying the tracked file and relaunching the fixture from a fresh state succeeded. The GitHub workflow checks out the complete project.

The guest ran `bash infra/ci/start-native-login-fixture.sh`. With a real Go Dex owner session through the pinned Caddy gateway, the registration request without a bridge credential returned HTTP 403. With the private bridge file it returned HTTP 201 and an active local Space. Binding a new instance returned HTTP 201, polling returned the scoped human lease, and polling after logout returned HTTP 403. All assertions passed on first start. The guest then ran `bash ~/ci-fixture/native-login/restart-control-plane.sh`; the same registration assertions passed with a fresh login. The external Linux host reached the guest's TLS health endpoint over pinned SSH, and anonymous access to the Space list returned HTTP 403.

Immediately after service restart the product verification command returned a failed page-list receipt for the suspended cloud Space. The authenticated owner reopened that Space with `POST /product/runtime`, as the Mac journey does. With the guest fixture's `client.env`, issued test credentials and CA bundle, `bun infra/worker-image/product-https-client.ts verify` then exited 0. Eight groups passed, including separate SDK/CLI processes, isolation of two worker Spaces, persistence through runtime replacement, rejection of a stale operation after takeover, revocation of a live stream, credential expiry and WSS reconnect. The viewer received 4,963 JPEG bytes. The two resource samples counted 14 Chromium processes each. The private observer's session count fell to zero after cleanup. Packaged Mac input and the native client-side browser restart require their separate runs.

## Interrupted relay setup

On December 2 on Linux x86_64, a shell regression check interrupted the operator process immediately after a simulated successful first GitHub secret write. GitHub and Docker were replaced with local command stubs for this check. On outer revision `ec9e807`, the signal arrived before the secret name was added to the cleanup list. The process exited 130 and the simulated Linux peer secret survived. With the cleanup list updated before the write, the same signal gave exit 130 and cleanup removed both the simulated peer secret and relay. `bash -n infra/ci/relay/serve.sh` exited 0. The earlier hosted runs above exercised the actual network.

### Two WireGuard routes from the hosted Apple Silicon Mac

On December 2, 2026, revision `1027807ac828bb2ec773ed42bb0e22b2b3606586` ran on GitHub's `macos-26-arm64` and `ubuntu-24.04` runners. The approved Linux relay issued two Mac peer keys and accepted only the test SSH connection between each peer and the Ubuntu runner. The Mac ran `bash infra/ci/verify-macos-worker-network-paths.sh`. Each route had to select the interface for its own public key, reach the pinned SSH host, present its expected source address to Ubuntu, verify the private issuer's TLS certificate and complete Go Dex PKCE sign-in as the same nonempty account subject observed independently on Ubuntu.

The primary peer (`10.219.198.3`) passed at 13:35:44 UTC. The Mac took the initial interface down and activated the second peer (`10.219.198.4`), which passed at 13:35:53. The worker received the Mac's completion marker. Both jobs exited 0. The relay container and both temporary environment secrets were removed and their absence verified. This run exercised two overlay paths on the same underlying network. The packaged viewer's live stream recovery and trusted input on the second path remain part of the full browser acceptance. [Mac log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46892085324/job/143498614955) · [Ubuntu log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46892085324/job/143498615267).

### Traffic shaping on the hosted Ubuntu worker

On December 2, the GitHub-hosted arm64 Mac ran `bash infra/ci/verify-macos-worker-network-paths.sh` against the Ubuntu 24.04 worker at revision `a6e291ebac90de52aded1dae77933d779f752b36`. The first route passed pinned SSH, private issuer discovery and authenticated PKCE. The Mac then switched peers and applied the packaged acceptance traffic profile to the worker’s `ccworker` interface through its pinned SSH connection. Netem was configured for 1,024 kbit/s, 50 ms delay and 0.5% random loss. The second sign-in matched the Ubuntu account. The interface queue reported 20,923 bytes across 57 packets and zero observed drops in this short exchange. The Mac cleared the queue before signaling completion.

Both jobs exited 0 at 14:50 UTC. The relay operator exited, and removal of the container and both temporary GitHub secrets was verified. The product still needs a packaged Mac run to measure its visible input latency over this interface. [Mac log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46906081142/job/143548525562) · [Ubuntu log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46906081142/job/143548526240).

### Credential inspection of test evidence

On December 2, a read-only Python byte scan inspected all 93 files under the public evidence directory at `a47de77`, the eight files from the clean `be751e0` Linux regression report, and the complete two-route Actions log. It compared each file with the exact disposable Dex passwords and private-key body lines from that regression. It also checked for signed JWTs, GitHub token formats, PEM private-key headers and WireGuard private-key assignments. Zero files matched any check. The evidence tree contained no screenshots. The hosted run's temporary secrets had already been removed, so their individual values were unavailable for exact comparison. Packaged Mac acceptance artifacts require a separate inspection.

## Mac product client and Linux browser over WireGuard

On December 3, 2026, public revision `93a3e62d80a221649a1cdba85225505b634b0fab` ran the native network workflow with `runner=macos-26` and `product_probe=true`. The client ran on a GitHub-hosted Apple Silicon Mac. A separate Ubuntu 24.04 job ran the sandboxed, installed Google Chrome 158.0.8127.88, the product gateway and Go Dex. The approved Linux machine supplied the temporary relay. Both Actions jobs exited 0 at 02:10 UTC. [Workflow and job logs](https://github.com/W3DevTech/cloud-chromium/actions/runs/47016910285).

The Mac ran `bash infra/ci/verify-macos-worker-network-paths.sh`. Pinned SSH, TLS issuer discovery and independent PKCE sign-in matched the Ubuntu subject on the primary and alternate WireGuard routes. It then ran `CLOUD_CHROME_TEST_SYSTEM_STORE=1 bun infra/worker-image/product-https-client.ts verify` over the alternate route. The following expected results passed.

- An owner could list and operate its Space. A second account could neither see that Space nor use its commands. The worker credential enforced its operation and Space scope.
- A separate Task CLI process read its product credential from macOS Keychain, completed its Task and preserved the human tabs. Logout revoked the session.
- Two Linux browser Spaces kept separate accounts on the same origin. Replacing a runtime preserved its cookies and rejected the old worker token. Taking over a Space closed its agent viewer and rejected stale navigation while the other Space retained its account.
- Removing membership closed the active stream. Readmission left the earlier worker token revoked. An expired token failed, and the same authorized session obtained a working replacement.
- Reconnect opened a fresh live stream for the same Space, page and runtime generation. The WSS viewer received a 5,683-byte JPEG. Logout revoked the live viewer, worker credential and unused viewer ticket.

Ubuntu observed the Mac completion marker. Both runners tore down their interfaces. The operator verified that the relay container and both temporary GitHub environment secrets had been removed. The packaged Cloud Chromium UI, physical sidebar interactions and local-to-worker moves remain in the full acceptance workflow.

The completed job setup logs place the Mac in MacCloud `westus` and the Ubuntu worker in AWS `us-west-2`. The placement collector read each job independently using `infra/ci/record-hosted-location.sh 47016910285 1` with the job names `mac` and `worker`. Both commands exited 0. [Mac placement](product-macos-placement.json) · [Worker placement](product-ubuntu-placement.json).
