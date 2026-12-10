# Spaces layout: remaining spec items

Status: **in progress** (started 2026-12-10 at the user's request).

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
