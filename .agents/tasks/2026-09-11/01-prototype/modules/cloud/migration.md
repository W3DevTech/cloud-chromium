# Move tab / session migration

Parent: [M06](../06-remote-tabs.md). Proposed code: `transfers.ts`, `transfer_dialog.*`, versioned transfer contract.

## Required prototype path

1. User chooses source tab and destination Cloud Space (existing or new).
2. Record transfer ID, URL, source/destination Space IDs and source tab generation; authorize access to both.
3. Allocate/reconnect destination, open URL with destination profile. Keep source intact until success.
4. Report destination ready, login-required, failed or cancelled. Readiness is a responsive correct target, not proof the user is authenticated to the website.
5. Close source after successful move acknowledgment; on uncertainty retain it and report the outcome. Retries resolve the transfer ID rather than duplicating tabs.

Accepted loss: unsaved forms, page JS memory, in-flight activity and transient UI state. Do not migrate a local renderer process into Linux or imply cookies alone reproduce a page.

## Optional session transfer (D4, not a required R3 dependency)

- Export only explicitly selected/supported site data into a new or explicitly approved destination profile; use encrypted, short-lived transport and no credential-bearing logs.
- Do not copy a live profile directory across operating systems. Encryption, version compatibility, IndexedDB/service workers and device-bound sessions need separate handling.
- Never merge source cookies into an existing destination account by default. Website reauthentication is a normal supported outcome.
- Keep one authoritative runtime per Space. Creating a cloud copy creates a new independent Space; bidirectional session synchronization is not part of this prototype.

Tests: existing destination logged in as Account B stays B; source failure retains tab; repeated request is idempotent; rejected transfer does not disclose source site data to destination user.
