# M05 — Persistent Cloud Spaces

Objective: an authorized team user can run an isolated Space on a cloud worker and reconnect to its existing session.

Code/data-model assignment: [WP-06](../implementation/cloud-control.md); capture integration: [WP-07](../implementation/remote-surface.md).

## Proposed files / references

- `services/control-plane/src/{spaces,runtimes,scheduler,leases,signaling,artifacts}.ts`.
- `services/worker/src/{supervisor,profile-volume,auth,session-registry}.ts` plus Chromium native runtime endpoints.
- `infra/{worker-image,development,cloud}/`; choose actual provider configuration only after D2 resolves.
- [Streaming detail](cloud/streaming.md), [profile boundaries](spaces/profiles.md), [ownership](spaces/control.md), [identity](04-identity.md).

## Runtime contract

- One Space → one authoritative worker/profile writer; use distinct volume and isolation identity for every Space. Scheduler cannot mount a live profile twice.
- Separate allocation state (`starting/running/disconnected/stopped/failed`) from controller ownership (`human/agent/unowned`). Viewer disconnect does not itself delete a profile.
- Persist team/Space IDs, runtime generation, profile location, tab URL checkpoints and artifact ownership. Enforce limits for worker count, idle timeout, storage and cost.
- Keep renderer sandboxing enabled. Never treat an incognito CDP BrowserContext as the complete persistent or tenant isolation solution.
- Cloud agents execute against worker-local native APIs. Mac clients send authorized input and receive streams; they do not re-execute the page locally.
- Use a local Linux environment for early iteration, but reserve a hosted acceptance gate. Own session setup/auth and selected transport infrastructure are required (TURN if needed); Google's CRD backend is not assumed available.

## Key results

- **C1:** simultaneous Spaces A/B have distinct profiles, files/artifacts and runtime authority; cross-team/Space requests and wrong-volume attachment fail.
- **C2:** graceful stop/start preserves each Space's cookie/storage fixtures; crash recovery reports interrupted tasks, prevents dual writers and refreshes live tab handles.
- **C3:** client disconnect/reconnect attaches to the same surviving Space, while obsolete epochs and replaced-runtime tokens are rejected.
- **C4:** a hosted Linux worker passes the same identity, isolation and reconnect checks from the macOS client. Record provider/region, rendering mode, persistence behavior and measured resource use.

Track in [status.md](../status.md). D2 blocks hosted deployment, not local contracts/supervisor work.
