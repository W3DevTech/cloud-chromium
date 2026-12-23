# Spaces sidebar restyle (2026-12-22)

Changes, limited to the Spaces sidebar:

- "New tab" is an outlined 34px pill pinned to the bottom of the sidebar; the tab list scrolls above it.
- New tabs open at the bottom of the list. This reverses the "new tab at the top" behaviour of SP-01 (`.agents/tasks/2026-12-10/02-spaces-gaps`).
- The "Cloud browsing: on" text is now an icon button just after the collapse button. It opens `chrome://cloud-chrome-status/`, shows only while cloud browsing is on, and follows the Labs setting live. The icon is our own plain cloud (`chrome/browser/cloud_chrome/vector_icons`), as Chromium's set only has upload and off variants.
- Tab rows are 34px fully rounded pills; the selected one is filled and outlined. Pinned tiles are unchanged.
- The first-run "Welcome to Spaces" card moved above the tab list, so the button is at the bottom while the card shows.
- In a short window the tab list shrinks before the button is pushed off. With the first-run card showing, a window under about 420px tall still cuts the button off.

## Screenshots (Linux, Xvfb, temporary profile)

| File | Shows |
| --- | --- |
| `sidebar-few.png` | 7 tabs, dark |
| `sidebar-many.png` | 40 tabs, list scrolling |
| `sidebar-first-run.png` | first-run card |
| `sidebar-light.png` | light theme |
| `sidebar-rtl.png` | right-to-left |
| `sidebar-labsoff.png` | cloud browsing off |
| `sidebar-peek.png` | hover peek of a collapsed sidebar (taken inside a browser test) |

## Tests

`browser_tests` filtered to Space, cloud status, command bar, vertical tab, tab strip, tab view, split, group, pinned and new tab button suites: 870 run, 865 passed, 4 skipped, 1 failed (`HorizontalTabViewTest.HitTest`). That test maximizes its window, which needs a window manager; the run had none. It passes 3 of 3 under openbox.

Not done: no macOS build or run (the window-controls case is covered only by a test that sets a control width) and no unit tests.
