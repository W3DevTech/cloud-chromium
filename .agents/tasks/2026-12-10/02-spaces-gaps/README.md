# Spaces layout: remaining spec items

Status: **built and reviewed on Linux; macOS pending CI** (2026-12-11).

| ID | Build commit | Sonnet review | Fix commit | Evidence |
| --- | --- | --- | --- | --- |
| SP-01 | `3a1b275` | ok, 4 minor | — | [SP-01](evidence/SP-01-card-newtab-peek.md) |
| SP-02 | `819566b` | ok, 4 minor | — | [SP-02](evidence/SP-02-per-space-persistence.md) |
| SP-03 | `e60a73e` | 1 important (a Space switched to during a background capture could stay blank), 2 minor | `2b6ea8b` (all 3) | [SP-03](evidence/SP-03-thumbnails-close-confirm.md) |
| SP-04 | `0f07122` | 1 important (cross-profile drop closed the source tab when the destination committed an error page), 3 minor | `0c12e12` (all 4) | [SP-04](evidence/SP-04-reorder-and-tab-drop.md) |
| SP-05 | `271997b` | 4 important (persisted bindings per profile, window Spaces never kept live or pairable, untested window paths, stale bindings on close), 2 minor | `c814278` (all 6) | [SP-05](evidence/SP-05-space-per-window-registry.md) |

Minor review findings for SP-01 and SP-02 were not sent to a fix run; they are in the review results; the important-finding reports are in [reviews/](reviews/) and are test-coverage or evidence-wording gaps, not defects.

Combined Linux regression on the final tree (2026-12-11), `SpaceLayout*:SpaceRestore*:CommandBar*:CloudStatus*:CloudChromiumProductName*:SpaceProfile*:SpaceInput*:SpaceSidebar*:DevToolsActionExecutor*:NativePageRuntime*:SnapshotRefs*`: 99 run, no failures, 2 skipped (need the isolated-X11 XTest helper).

macOS: no macOS build of this work has completed yet. The build for `d562068` never got a hosted macOS arm64 runner, and later ones were superseded by newer pushes; the build for `c814278` is the first to carry everything.

The Spaces layout (commit `721f17e`, keep-live `29aa0a8`) covers most of [spec.md](spec.md), a copy of the spec artifact. These items cover what was not built. macOS-only behaviour (Dock, Mission Control, Window menu, traffic lights) still needs the macOS CI build or a Mac.

| ID | Item | Spec |
| --- | --- | --- |
| [SP-01](items/SP-01-card-newtab-peek.md) | Rounded content card, new tab at the top, hover peek | §1, §2 |
| [SP-02](items/SP-02-per-space-persistence.md) | Sidebar width and collapsed state per Space; restart restore; pinned tabs survive restart | §1, §2, §5, acceptance |
| [SP-03](items/SP-03-thumbnails-close-confirm.md) | 30 s thumbnail refresh; ⌘⇧W confirmation | §3, §5 |
| [SP-04](items/SP-04-reorder-and-tab-drop.md) | Drag to reorder Spaces; drop a tab onto a Space tile | defaults, §5 |
| [SP-05](items/SP-05-space-per-window-registry.md) | Key Spaces by window, not by profile | decision 1 |

Kept as is (decision recorded): the sidebar toggle uses Ctrl+Alt+B on Linux/Windows and Cmd/Ctrl+Shift+L everywhere, because ⌘⌥B is the Bookmark Manager on macOS.

## Process

Same as [the QA follow-ups](../01-qa-followups/workflow.md): one item at a time, a haiku agent launches opencode `aistack/coding-go`, the orchestrator checks the result (patch regenerated and applying at `f1f1c8b`, outer tests and typecheck, Linux build, the item's browser tests plus the guard suites `SpaceLayout*`, `CommandBar*`, `CloudStatus*`, `CloudChromiumProductName*`, `SpaceProfile*`, `SpaceInput*`), then commits to `main` and pushes. After all items, Sonnet reviewers check each item against the spec and the code; confirmed findings get one fix run with the same checks.
