# Ordinary-tab close and beforeunload on Linux

On December 3, 2026 two diagnostics ran on the approved Linux x86-64 host with the staged fork executable SHA-256 `f9c88b81ec971eac61ae9b817f616e573e550f18409c078733b4da9e02566373`. Both used the signed-in move fixture with a real source website, physical activation and a beforeunload handler. The expected behavior was that a user could dismiss the prompt and retain the source. These diagnostics used the existing fork to investigate the native close primitive ahead of the packaged UI test.

- With the transfer panel in front, the diagnostic invoked the native document-identity and conditional-close operations against the source. The close reported success, the source disappeared, and the diagnostic observed no dialog. It exited 1. Private run log SHA-256 `70d8bc16c63b16afbc94054a3add0d64c777b50aadbe026aee409a13275371e9`.
- With the source focused, a physical Ctrl+W displayed the real beforeunload dialog. The source remained until physical Enter confirmed the close. This positive control passed. Private run log SHA-256 `13a4f4be823d1d33b40132e1bab3f619749eda263bcc7a0a07e5ea99017749c1`.

The transfer candidate requires a packaged demonstration of the normal tab-close prompt while the transfer panel is active, preservation on dismissal or intervening loss of authority, and success only after the selected source is destroyed.

Two separate Apple Silicon compile jobs stopped in the Mojo parser at the reserved field name `handle`. Build-only candidates do not satisfy the transfer acceptance test. [First compilation](https://github.com/W3DevTech/cloud-chromium/actions/runs/47003656848) · [Second compilation](https://github.com/W3DevTech/cloud-chromium/actions/runs/47005451148) · [Renamed-field compilation](https://github.com/W3DevTech/cloud-chromium/actions/runs/47008805622).
