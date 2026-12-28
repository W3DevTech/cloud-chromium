# Mobile architecture

The concept covers Browser, Spaces, Agents, Machines and Vault. It illustrates the proposed user experience. Pairing, biometric checks and agent results in the HTML are simulations.

## Local browsing

Browsing should work without an account or paired computer. Spaces group tabs. Profiles own browsing data. Two Spaces in one profile can share a login. Separate profiles need isolated website data stores. If the device cannot isolate profiles, disable that option and explain why.

## Connected features

Use the shared [machine contract](../../../packages/contracts/src/machine.ts) as a reference for pairing. A link transfer sends a URL only. Opening it uses the destination profile's session. Treat remote interaction with a live tab as a separate feature.

A phone that approves logins needs a narrowly scoped permission. Existing full machine access is broader than an approval requires. The desktop holds the password and validates a single-use decision against the pending task, site, document and form before filling. Reject stale or replayed requests. Never send the saved password to the phone or expose it through agent output.

Show success only after the computer confirms the fill. A completed fill does not establish that the website accepted the login.
