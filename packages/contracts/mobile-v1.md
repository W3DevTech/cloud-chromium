# Mobile companion v1

The Linux companion listens on its Tailscale IPv4 address on port 7844. HTTPS uses the computer's own tailnet DNS certificate. The companion is separate from the full-access machine protocol. A pairing never grants control of a tab, access to the agent stream or access to password contents.

Send application/json by POST to /mobile/v1 with Authorization Bearer. Do not follow redirects, cache responses, log bodies or put tokens into URLs. A non-200 response means the result is unknown. Refresh before deciding again.

* A private invitation has the form `cloudchromium-mobile:<node>.<tailnet>.ts.net#<48 lowercase hex digits>`. Use its fragment as the bearer once within five minutes with `{"op":"pair"}`. The optional key is the base64 uncompressed X9.63 point of a biometric-gated P-256 signing key. Without a key, allow is unavailable. The response token replaces the invite for this process for up to 30 days.
* status returns agents (id, task, client) and asks (id, task, site, profile, optional challenge). The browser supplies the site. Treat agent labels as untrusted text. Only pending saved-login unlocks appear.
* allow requires id and proof, the base64 DER ECDSA SHA-256 signature over the exact UTF-8 bytes of the latest challenge. A refresh invalidates prior challenges. A challenge expires in 90 seconds. A valid decision consumes the ask on the bridge even if the desktop becomes unreachable. The browser independently checks its open ask and the existing login grant at fill time.
* deny takes an ask id. stop takes an agent id. send takes an absolute HTTP(S) url. forget revokes the pairing. These and allow return an empty JSON object on acceptance. Acceptance never implies a fill, a successful login or a loaded page.

One paired phone per foreground companion. Stopping it revokes all access. Anyone with the invitation can enroll a key. Only pair your own trusted device. The protocol verifies possession of the enrolled signing key, with biometric policy enforced locally by the native app and OS. It does not remotely attest the phone or protect against an attacker controlling the Linux account.
