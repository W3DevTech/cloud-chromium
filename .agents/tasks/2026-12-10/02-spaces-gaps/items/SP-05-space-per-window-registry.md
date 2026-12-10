# SP-05 Key Spaces by window, not by profile

Spec: `../spec.md` decision 1. This is the largest item; keep behaviour for existing single-window-per-profile users identical.

## Current state
`SpaceRegistry` / `SpaceProfileManager` / `SpaceBrowserService` key Spaces by profile (`GetSpaceForProfile`, `GetLocalSpaceForProfile`). The window model sits on top in `SpaceWindowSwitcher`. With several Space windows in one profile, cloud bindings (`native_bindings_`), control leases (`SpaceControlLeaseRegistry`), the command bar's current Space and tab transfer all resolve to the profile's single Space, so they cannot tell the windows apart. `ShouldKeepSpaceLive` also resolves by profile.

## Work
1. Give every Space window a stable Space id (session-persistent; the window's session id plus a generated UUID kept in session restore extra data is fine). Existing local Spaces (`local-<uuid>` profiles) map their first window to their existing id so nothing breaks.
2. Make the registry resolve `window → space id` (and `space id → window`), keep `profile → [space ids]` for profile-level lookups. Update callers: lease registry and input gate (`space_input_event_handler*`), native bindings (cloud pairing), command bar current-Space and Move rows, `ShouldKeepSpaceLive`, the status page (QA-04) "Active Space" row, tab transfer.
3. Leases/bindings for a Space apply only to that window; another Space window in the same profile stays human-controlled and unbound.
4. Keep the outer contracts (`packages/contracts`) unchanged unless a field is truly required; if changed, update consumers and tests together (AGENTS-reference).

## Tests
- Two Space windows in one profile: an agent lease on one gates input only in that window (`SpaceInputEventHandler` tests pattern), keep-live applies only to it, the command bar shows the right current Space in each.
- Existing suites stay green: `SpaceLayout*`, `CommandBar*`, `CloudStatus*`, `SpaceProfile*`, `SpaceInput*`, `SpaceSidebar*`, `DevToolsActionExecutor*`, `NativePageRuntime*`, `SnapshotRefs*`.

## Evidence
`evidence/SP-05-space-per-window-registry.md`, including what still resolves by profile and why.
