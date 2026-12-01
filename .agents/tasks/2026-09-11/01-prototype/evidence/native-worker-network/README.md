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
