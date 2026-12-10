# QA-05 First launch opens https://cloudchromium.w3dev.app/

## Request

When someone opens CloudChromium for the first time they should see `https://cloudchromium.w3dev.app/`, so they learn what extra things the browser gives them.

## Facts

- The site does not exist yet (QA-06 builds it). The URL must not be hard-coded to something that 404s in a release; gate the release on the site being live.
- Chromium already has first-run machinery (first-run tabs, `master_preferences` `first_run_tabs`, the `StartupBrowserCreator` first-run path). Locate the pinned fork's equivalents rather than adding a new mechanism. Proposed native symbols must be verified against `deps/chromium`.

## Work

1. Find the first-run URL list in the fork's startup path and add the site as the first-run tab, shown **once per profile/user-data-dir**, in a normal (non-incognito) window.
2. Keep it out of the way: no effect on later launches, on `--no-first-run`, on automation/test runs (the CI browser tests and the Mac-Linux acceptance must not open it), or on the headless/CDP launches the repository uses.
3. Make the URL a single constant with a command-line/Finch override for tests (for example `--cloudchromium-first-run-url`), so tests can point at a local page without network.
4. Decided: the site opens on the first launch of every profile regardless of the Labs state.
5. The site should offer the "enable Cloud browsing" instructions; the page can link to `chrome://settings/labs`. Note that web pages cannot normally navigate to `chrome://` URLs, so the page should show the path as text with a copy button instead of a link.

## Acceptance

- Fresh user-data-dir on macOS: first launch shows the site in the first tab; second launch does not. Evidence with commands and screenshots.
- Existing tests and acceptance workflows still pass unchanged (they use `--no-first-run` or the override).
- If offline, the browser still starts and shows the stock new tab; no error page blocks launch.

## Depends on

The URL being live (QA-06) before a release that contains this change. The code can be written and tested earlier with the override.
