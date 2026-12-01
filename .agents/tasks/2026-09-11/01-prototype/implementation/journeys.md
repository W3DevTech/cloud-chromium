# WP-08 — User journeys and transfer state

Parent: [M06](../modules/06-remote-tabs.md). File ownership: native Space switcher/account/cloud-tab controls; `services/control-plane/src/transfers.ts`; shared transfer contract.

## Screens and actions

| Surface | Required interaction / failure state |
| --- | --- |
| Product sign-in | Own issuer login, callback progress, cancellation/error, signed-in team and logout; separate from website login |
| Space switcher | Create local/cloud Space, list name/location/controller, select independently, rename, explicit delete; loading/offline/failure distinguished |
| Space control indicator | Human/agent owner, named task, take over, pending worker acknowledgment, expired/disconnected state; no global browser toggle |
| Tab chrome | Correct URL/title/navigation/loading and local/cloud indicator; remote origin visibly distinct from internal viewer URL |
| Move to Cloud | Destination picker, existing-account explanation, creating/connecting/opening/ready/failed/cancelled; retain source on failure |
| Downloads/uploads | Choose local files/save path, progress, cancel, transfer failure/retry; display originating Space |

## Transfer implementation

`transfers.ts` owns `requested → destination_allocating → opening → ready → source_close_requested → completed`, with terminal failed/cancelled and retryable uncertain outcomes. Persist destination tab ID before asking the source to close. Every retry returns/resumes the same transfer; revalidate source tab generation before close so a user-navigated replacement is not closed accidentally.

Opening the destination calls its native navigation adapter (`NavigationController::LoadURLWithParams` for a local worker-backed tab). Existing destination profile/account wins. New destination starts independently; optional credential transfer requires its own selected-data workflow and is not bundled into URL move.

Source-close failure after remote readiness leaves both tabs and reports partial completion, rather than rolling back successful remote browsing or claiming the original is gone. Source disappearance while allocating cancels or completes according to explicitly recorded transfer state; never act on a recycled ID.

The Chromium adapter captures an opaque primary-document identity before any
destination effects. The fork exposes target-scoped `Target.getDocumentIdentity`
and `Target.closeTargetIfUnchanged` commands; the latter compares the live
document token and committed URL, rejects a pending browser navigation, and
starts closing on the same browser UI task. The adapter waits until the target
disappears before recording source closure. A browser without these commands
keeps the source open and reports a partial move.

An HTTP destination adapter now provides a transport seam for a local source
runtime and a separately addressed remote destination command endpoint. It
allocates by a transfer-stable command ID, opens through the remote authenticated
command API, records the remote page URL and transfer generation from the
navigation receipt, then makes a fresh unique `pages.list` request immediately
before local source close. A remote lease/session rejection, replaced page,
lost reply or changed ready document retains the source. The remote URL must use
HTTPS outside loopback, and bearer requests reject redirects. A standalone
source runtime can register the remote endpoint through
`CLOUD_CHROME_REMOTE_DESTINATION_*`; the `cloud-chrome move` CLI enumerates the
existing local Space tabs and uses its selected active tab by default. It does
not start a browser. A pinned-HTTPS Linux integration test uses separate real
source and destination Chromium profiles and confirms URL reopening through
the CLI. The hosted Mac acceptance now starts a temporary headful local source
runtime, applies account C through the SSH-forwarded fixture, obtains fresh
destination lease scope with the fixture owner session, and requires native
atomic completion into the guest's account D profile. That hosted path remains
unverified until the Mac/Linux acceptance workflow runs with the rebuilt fork.

A remote check and a local native close cannot be atomic across hosts; a remote
destination can change in the interval between the final check and source
close. The source close itself remains atomically fenced to its captured
browser document. This transfers the URL and checks fresh destination state;
it does not migrate live JavaScript or the source login session.

## Scope / visible limitations

The user accepted loss of unsaved page state. Re-login, remote latency and unsupported device bridges remain possible. Restoring a cloud profile is not restoring active JavaScript. A Space is never simultaneously writable in local and cloud runtimes.

D6 is a visual architecture decision: one physical Mac window hosting all profile-bound Spaces versus coordinated separate profile windows. Do not silently equate a global list of windows with the final desired workspace UX.

## Tests

Existing destination Account B remains B; source Account A remains A until close; duplicate move creates one destination; wrong-Team/Space denies; source navigation during transfer prevents stale close; disconnect at each phase yields an honest resumable outcome. UI checks verify that taking B never steals control of A.
