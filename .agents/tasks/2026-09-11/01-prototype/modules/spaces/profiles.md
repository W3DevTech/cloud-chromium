# Space profile boundary

Parent: [M02](../02-spaces.md). Proposed implementation: `space_profile_manager.*`, `space_registry.*` in the fork's `chrome/browser/cloud_chrome/spaces/`.

- Assign a persistent Space UUID and separate Chromium Profile/BrowserContext. Do not implement isolation as tab groups alone or a shared profile with cookie-prefix tricks.
- All tabs/tasks in a Space use its profile; no profile is shared across Spaces. Product account identity stays outside website cookies.
- Local implementation may use multiple Chromium profiles within one browser process; validate native window/tab routing rather than assuming arbitrary tabs can be reparented across profiles.
- Cloud implementation uses separate worker isolation and its own user-data directory/volume per Space. Only one live writer mounts a profile. Profiles are session boundaries, not substitutes for tenant OS isolation.
- Persist Space metadata, runtime location, profile reference and tab URL checkpoints. Reconstruct live handles after restart; do not persist raw pointers/CDP targets as durable IDs.
- A moved tab across Spaces is reopened in the destination profile, not reparented with the source site's credentials. Explicit import is a separate workflow.
- Space deletion is explicit and separately authorized; finishing an agent Task releases its lease and handles agent-created tabs according to keep rules, without deleting the Space/profile.
- Keep downloads, clipboard brokers, permission grants and extension state scoped too; test these boundaries rather than checking cookies alone.
