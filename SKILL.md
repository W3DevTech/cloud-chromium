---
name: cloud-chrome-control-plane
description: Use the standalone Cloud Chromium control plane and its per-Space command API.
---

# Cloud Chromium control plane

The Linux worker runs one Chromium process per open Space. The control plane
routes commands to the Space identified by the request. Browser profiles,
product sessions and control leases have separate lifecycles.

## Connect

Use the configured control origin. For a local server the default is
`http://127.0.0.1:8787`. Check `GET /healthz` to confirm that the process
is ready. Operator clients authenticate with the token configured by the
server administrator. Product clients sign in through the configured
issuer and use `/product/commands`.

## Operate a Space

1. List Spaces available to the authenticated principal. Use `GET /spaces`
   for the operator API or `GET /product/spaces` for the product API.
2. Open the selected Space and obtain its current runtime generation and
   lease epoch. List its pages to find the required page ID.
3. Use the SDK to attach to a Task and submit commands with a unique request
   ID and a deadline. An explicit takeover changes the lease epoch.
4. A person can take over while an agent works. From then on every agent
   action fails: the receipt keeps its `errorCode` and adds `refusal`
   (`takeover_pending`, `person_in_control`, or `snapshot_required`). After the
   person hands control back, the next action fails with `snapshot_required`
   and the new lease epoch (`refusal.currentEpoch`); send `page.snapshot` (or
   `page.frame_snapshot`) with that epoch, then act on the new references.
5. After a replaced runtime, list its pages again and refresh references.
   After an uncertain mutation, inspect the receipt and observed page state
   before issuing another command.

[Control-plane configuration](https://github.com/W3DevTech/cloud-chromium/tree/main/services/control-plane) ·
[CLI examples](https://github.com/W3DevTech/cloud-chromium/tree/main/apps/cli) ·
[Product sign-in](https://github.com/W3DevTech/cloud-chromium/tree/main/services/auth-server)
