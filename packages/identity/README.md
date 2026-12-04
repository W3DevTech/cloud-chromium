# Bounded identity foundation

This package owns a provider-neutral product login/session seam and a
deterministic in-memory provider for tests. A `ProductSession` identifies the
product subject only; it is not a website cookie and is never copied into a
Space's website profile.

The [local Dex setup](../../services/auth-server/README.md) is the project's
runnable Go OIDC issuer for development and integration. It supports the
registered native public client and loopback callback; local accounts can be
generated as fixtures or supplied through an owner-only credential file.
The issuer is disposable and memory-backed.

The public-client OIDC adapter uses openid-client for HTTPS discovery, S256
PKCE, nonce and issuer/audience checks, and ID token signature validation
against the issuer's published keys. It issues short-lived local session IDs.
The deterministic provider still exercises login
correlation, one-time code use, expiry, and logout. The control plane's worker
token fixture uses opaque process-local references until signing and
key-management decisions are made.

This local provider selection does not decide the production issuer, account
directory, DNS name, deployment or durable storage.
