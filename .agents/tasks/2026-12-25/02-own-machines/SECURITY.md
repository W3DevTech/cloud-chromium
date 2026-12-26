# Your own computers: security review

Reviewed 2026-12-26, on commit `24fa210` plus the fixes described here.

## Recommendation

**Do not turn the release switch on yet.** The code is ready. Two things outside the code are not:

1. **The GitHub settings that protect the signing key are missing.** Read again on 2026-12-26: `release-signing` has no reviewer and no tag limit, there are no rulesets, `main` is unprotected, and immutable releases and required commit pins are off. Anyone who can push a branch can write a workflow that reads the key, and can then sign updates for every browser and paired computer. The steps are in `RELEASING.md`, "Who holds the signing key".
2. **It has never run between two real computers over Tailscale**, and the split release jobs have never run on GitHub. Try the first with a build made by hand, and the second with one release while the switch is still `off`.

After both, I recommend turning it on. `infra/machine/release-switch.txt` was not changed.

## What was attacked

Three reviews and this final check, on 127.0.0.1 with throwaway folders and the real CloudChromium 160.

| Who attacks | Result |
|---|---|
| A stranger, or another website, calling the service | Nothing got in without a valid code or session. DNS rebinding, foreign origins, hidden routes, used links and malformed requests were refused. |
| Another account on the paired computer | Could not read the state, the key or the control socket. Could make the program believe it was broken (fixed). |
| A web page opened on the paired computer | Could not reach local files, local servers or the service. Could hold up, and even lock out, the profile (fixed). |
| A paired computer that turned hostile | Could not get past the key check or send commands here. Could crash the browser, fill the disk, open tabs and write history (fixed). |
| Hostile code inside a release package | Could read the signing key (fixed in the workflow; see 1 above for the rest). |

## Found and fixed

"Tried again" means that the attack was repeated against the fixed code in the final check.

| Problem | Now | Tried again |
|---|---|---|
| One answer of 918 KB froze and crashed the browser | 32 opened tabs are read per answer, 4 closes are sent at a time | Yes, 20,000 entries |
| The signing key was readable by the package under test | Separate jobs; the signing job runs nothing from the package and requires the hash made before anything ran | Yes, with a package whose programs leave a mark when run |
| Titles, addresses and history from a computer had no limit | 4 KB, 16 KB and 100 entries, 100 ms between readings | Yes |
| One click opened about 40 tabs | 3 per click or key, 30 a minute per computer | Yes |
| A computer wrote any address into the browser's history | Only after the person's own action, at most 10 in 15 seconds | Yes, see below |
| Another account could use up the health check, so `update` went back to the old release | The computer's own check is not limited | Yes: 331,110 requests in 25 s beside idle connections; `status` stayed right |
| One hung page held up all tabs of its profile | One line of commands per page | Yes, see below |
| Names made of invisible characters | Removed; the address is shown instead | By the shared test examples |
| Movable action tags and an unchecked Bun | Pinned to commits; Bun is checked against a committed hash | Yes: the four commits and the hash match what GitHub publishes |
| A paired computer never heard that its release is unsafe | It reads the signed manifest daily; `status`, `pair`, `update` and Settings > Machines say so | By tests |
| An old release could pass as the newest | A note when it is over 90 days old | By tests |

### Fixes that did not hold, repaired in the final check

- **History.** A computer could still move the tab back and forth between two entries and rename them each time. After a single click that put 40 addresses of its choice into the history, without an end. Such moves now count like new entries. Test: `MachineViewTest.GoingBackAndForthAloneIsNoVisit`.
- **Hung pages.** The fix worked only for a page that hangs after it was opened. With one that hangs from its first script:
  - Commands to other tabs still took 15 to 30 seconds, for as long as the page existed, and it could not be closed.
  - If it was among the saved tabs, **the profile no longer opened after a restart.** This was shown with the committed code too.
  - Now it is attached without its answer after 3 seconds and can be closed. The other tabs answer in under 0.1 seconds after that, and the profile opens again. This code also runs on the hosted cloud computer.
- **Frozen lockfile.** `bun.lock` is in `.gitignore`, so `--frozen-lockfile` pinned nothing in the workflows. The release job now installs no package at all (`infra/machine/link-workspace.sh`). The bundle is byte for byte the same as before.
- **A test the fix had broken.** `page_list` now works while another page shows a dialog. The integration test and `apps/cli/docs/mcp.md` still said that it does not.

## Still open

| What | Why |
|---|---|
| GitHub settings | Only the owner can change them. See the recommendation. |
| The signing key may already be known to others | Earlier releases ran the packaged browser beside it. There is no sign of misuse. A new key means that browsers installed today no longer accept updates, so this is the owner's choice. |
| Acceptance jobs install unpinned packages | They hold no signing key, and what they install is not shipped. Committing `bun.lock` would fix it, but may change how the site is built on Vercel. |
| The macOS package is stamped and tested in one job | Its hash is taken before the test, but later steps of that job could still be influenced. The signing job runs nothing from it. |
| A manifest has a date but no expiry | Someone who can write releases, without the key, can still offer an old one. It shows only after 90 days. |
| `system-install` starts the program in the home folder with `sudo` | A harmful program of the same user could replace it first. `DESIGN.md` 3.6 says so now. An installer that writes straight to `/opt` would close it. |
| A computer can put up to 10 addresses into the history after each action, and can retitle an address already there for a few seconds after a page loads | It follows from showing its pages as normal tabs. The entries carry no mark and stay when the computer is removed. |
| A page that hangs costs its profile up to 3 seconds once, then up to 1 second now and then | Some wait is needed to tell slow from hung. |

Accepted in the approved design: every paired browser has full access. Computers with the same Tailscale sign-in can use up each other's limits. Whoever uses a fresh link first is paired. A typed address and code trust the first computer that answers.

## Tests after the last change

| Tests | Pass | Skip | Fail |
|---|---|---|---|
| `./services` | 321 | 1 | 1 |
| `./tests/integration` | 153 | 3 | 0 |
| `./apps/machine` | 77 | 1 | 1 |
| `./apps/cli` | 254 | 1 | 0 |
| `./packages ./apps/site` | 465 | 88 | 1 |
| `./infra` | 75 | 0 | 0 |
| `cloud_chrome_unit_tests` | 534 | 0 | 0 |
| Browser tests: own computers, with the real program | 60 | 0 | 0 |
| Browser tests: cloud tabs, account, status, launcher, update | 121 | 2 | 0 |
| Browser tests: local agents | 195 | 0 | 0 |

`bun run typecheck` and the layout check are clean.

The 2 skipped browser tests need a local test cloud.

The three failures:

- **"closing a target during real Chromium navigation"** also fails without this work.
- **The site build** cannot find a font package that is not installed here.
- **`setup`** in `installed.test.ts`: `status` right after `stop` got "The service could not do that". It passed 3 of 3 times alone. `B2-B3.md` has the same one; the cause is not known.

## Not checked

- Real Tailscale, two computers, and a real reboot.
- The changed workflows on GitHub, and a download from a real release.
- macOS.
- Ubuntu's AppArmor block, `sudo` and a real systemd in this round.
- The final check ran as root, so with the browser's sandbox off.
- `check-linux-package.sh` on a real release package.
- A picture with huge dimensions, and fuzzing of Chromium's own JSON, TLS and WebSocket code.
- Known weaknesses in Bun 1.4.2.
