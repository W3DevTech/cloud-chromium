# WP-10 authenticated physical cross-Space drag on Linux

## Result

The authenticated Linux journey passed on December 3, 2026. A real XTest pointer
drag from A's ordinary tab chip to B's Space control displayed the native URL
reopen confirmation. Cancel kept the source in A and did not add it to B. Yes
opened the URL as a separate ordinary tab in B's existing browser window and
profile while A's source stayed open. The fixture-origin account remained `a`
in A and `b` in B before and after the reopen.

This verifies the Linux physical-input path only. The packaged macOS journey is
still required; this result does not replace or claim macOS acceptance.

## Provenance

- Outer checkout base: `c04562a22ce194796ac9f73f1fd155a88f584cae`.
- Platform: approved isolated Linux x86_64 host; dynamically allocated private
  Xvfb display, Openbox, private D-Bus session, and fresh profile/runtime dirs.
- Browser: staged Chromium `155.0.8052.0`; SHA-256
  `f9c88b81ec971eac61ae9b817f616e573e550f18409c078733b4da9e02566373`.
- Source patch SHA-256 for the four-file delta in this evidence's commit:
  `2ff656c60e7297d531f7a876eba68e01525df40e9b2f797c5f1e8f0dd07a3112`.
- Auth: private Go Dex fixture on loopback. Credential and CA values are
  intentionally omitted.

## Commands and checks

From the isolated checkout:

```sh
python3 -m py_compile tests/fixtures/x11-dialog-state.py
bun run typecheck
dbus-run-session -- bun tests/integration/native-login-smoke.ts --cross-space-drag-smoke
```

The native journey used `CLOUD_CHROME_TEST_CHROME_BINARY` and
`CLOUD_CHROME_TEST_WORKER_BINARY` set to the staged browser, the private Dex
issuer/CA/credentials, `NODE_EXTRA_CA_CERTS` for that CA, and
`CLOUD_CHROME_TEST_X11_WINDOW_MANAGER=openbox`. The command launched an isolated
Xvfb display and used the repository's XTest driver for mouse/keyboard events.
AT-SPI supplied accessible tab, Space, confirmation, and button bounds. The
confirmation probe matched its source-title prompt, excluded web document
content, and rejected distinct or ambiguous action centers.

| Check | Expected | Actual | Exit |
| --- | --- | --- | ---: |
| Python helper syntax | Valid | Valid | 0 |
| Outer TypeScript typecheck | Pass | Pass | 0 |
| Authenticated physical cross-Space journey | Cancel retains A; Yes reopens into B's existing isolated profile and window; A/B accounts remain distinct | All assertions passed | 0 |

The successful run printed these results: Dex sign-in used the state-checked
loopback callback without a pasted bearer; registered-Space tab reorder and
keyboard close preserved A's survivor and B's separate target/window/profile;
Cancel retained A without a B copy; Yes reopened the URL in B's isolated profile
while A remained; and the Linux authenticated physical cross-Space journey
passed.

## Earlier adapter failures

Earlier isolated attempts exposed ambiguous generic Cancel lookup, a dialog
probe that assumed the wrong accessibility role, and a PyGObject Text-interface
calling mismatch. One diagnostic run also found duplicate AT-SPI representations
of the same modal `DIALOG` and enclosing `FRAME`; the final helper accepts that
pair only when prompt, button centers, and containing bounds agree. The final
journey passed after these corrections. An intermediate run was stopped before
account assertions when the missing cookie seeding was identified; it is not
reported as a pass.

Raw logs and private fixture details remain in the isolated local runtime and
are not part of this evidence file.
