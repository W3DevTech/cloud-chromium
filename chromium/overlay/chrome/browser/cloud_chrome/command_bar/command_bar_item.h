// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ITEM_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ITEM_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cloud_chrome::command_bar {

// Row families. New kinds are appended, never renamed or reordered.
enum class CommandBarItemKind {
  kOpenTab,
  kSpaceSwitch,
  kSpaceNewLocal,
  kSpaceTakeover,
  kSpaceHandback,
  kSignIn,
  kStatus,
  // URL and search rows from the browser's autocomplete. Both open a new tab
  // in the current Space and are human effects (policy P1).
  kSuggestionUrl,
  kSuggestionSearch,
  // A tab of a cloud Space, read from pages.list. Read-only: selecting it
  // opens the cloud viewer for that Space and page, and the bar itself never
  // forwards input.
  kCloudTab,
  // A tab of ANOTHER local Space, produced only while the explicit All Spaces
  // toggle is on for the open bar. Selecting it activates that Space's own
  // window and then the tab inside it; the tab is never moved or inserted
  // across profiles.
  kOtherSpaceTab,
  // "Move this tab to a Cloud Space" (URL reopen only; page state and login do
  // not migrate). Selecting it switches the open bar to the Move picker; it
  // does not close the bar.
  kSpaceMoveTab,
  // A Cloud Space the user may move the tab to (Move picker only).
  kMoveDestination,
  // Resume the SAME move (same transfer id) after an uncertain or retryable
  // outcome (Move picker only).
  kMoveRetry,
  // Cancel the move in flight (Move picker only).
  kMoveCancel,
  // Leave the Move picker and return to the normal rows.
  kMoveBack,
  // A tab of ANOTHER device signed in to the same CloudChromium account, from
  // the synced snapshot ("Other devices"). Selecting it opens the address in a
  // new tab of the current Space. The page never supplies the address.
  kRemoteTab,
  // "Move to Cloud Space" for such a tab: opens it here, then switches the open
  // bar to the Move picker for that new tab (the existing URL-only move).
  kRemoteTabMove,
};

// What the open bar is listing. Owned by the service; the page only renders it.
enum class CommandBarMode {
  kList,
  // The Move picker: destination Spaces, then the progress of one move. The
  // normal tab, Space and suggestion rows are not produced in this mode.
  kMoveToCloud,
};

enum class CommandBarLocation {
  kLocal,
  kCloud,
};

// Which Spaces' data the bar may produce. The service owns this value; it is
// never derived from page input or remembered between shows.
enum class CommandBarScope {
  kCurrentSpace,
  kAllSpaces,
};

// Stable machine-readable reasons a row is shown disabled. Titles and
// explanations are presentation only; these codes are the contract. Codes are
// appended, never renamed.
enum class CommandBarDisabledReason {
  kNone,
  // An unexpired agent lease holds the Space at the binding's generation.
  kAgentOwnsSpace,
  // An unexpired lease belongs to a different runtime generation than the
  // window's native binding.
  kRuntimeReplaced,
  // There is no native transport for Take over / hand back yet.
  kTakeoverUnavailable,
  // There is no native sign-in entry point the bar can open yet.
  kSignInUnavailable,
  // Cloud rows. The browser has no product session of its own, so the
  // production tab source is a disabled provider: no data is read or faked.
  kCloudTabsUnavailable,
  // The profile holds no product session.
  kNotSignedIn,
  // The control plane rejected the product session as expired or revoked.
  kSessionExpired,
  // pages.list was refused because an agent holds the Space's lease.
  kPagesUnavailableAgentControl,
  // The cloud Space's runtime is stopped or failed. Distinct from the viewer
  // states below: there is no runtime to view at all.
  kCloudRuntimeStopped,
  kCloudRuntimeFailed,
  // The runtime is up but the viewer for this tab is reconnecting or its
  // grant expired. The tab exists; only the viewing session is not usable.
  kCloudViewerReconnecting,
  kCloudViewerExpired,
  // No activation path to the cloud viewer exists in this build.
  kCloudViewerUnavailable,
  // Move this tab to a Cloud Space. The Space is not paired with a product
  // Space, so there is no source Space on the server.
  kNotPaired,
  // The Space has no live control lease (none, unowned or expired), so a
  // strong-check action (Move) cannot run.
  kLeaseExpired,
  // No Move transport exists in this build: the browser holds no product
  // session the bar can use, so nothing is attempted or faked.
  kMoveUnavailable,
  // The window's active tab is not a movable http(s) page.
  kMoveNoEligibleTab,
  // The destination listing failed for a reason with no sign-in code.
  kMoveDestinationsUnavailable,
  // The user may access no Cloud Space the tab can move to.
  kNoMoveDestination,
  // The user may access this Cloud Space but cannot move into it right now:
  // they do not hold a live human control lease at its current generation.
  kDestinationNotControlled,
  // The tab navigated or closed after the move was offered.
  kMoveSourceChanged,
  // The move failed for a reason the destination or transport did not classify.
  kMoveFailed,
};

// Stable code for a disabled reason, e.g. "AGENT_OWNS_SPACE". Empty for kNone.
std::string_view DisabledReasonCode(CommandBarDisabledReason reason);

// Error codes for Execute results. Row reasons and execute errors are separate
// namespaces; execute errors describe why a click had no effect.
enum class CommandBarErrorCode {
  kOk,
  // Unknown, superseded, other-show, other-bar or forged item token.
  kInvalidItem,
  // The row is disabled, or fresh policy evaluation denies it.
  kRowDisabled,
  // The window is no longer a registered Space window.
  kWindowGone,
  // The tab or Space the row pointed at no longer exists.
  kTargetGone,
  // SetScope was refused.
  kScopeUnavailable,
  // A suggestion's destination is not an http(s) URL without embedded
  // credentials. Such rows are never rendered; this guards the execute path.
  kBlockedUrl,
};

std::string_view ErrorCodeName(CommandBarErrorCode code);

struct CommandBarItem {
  // Opaque per-snapshot token. Resolved only inside CommandBarService; the
  // page never supplies targets.
  std::string id;
  CommandBarItemKind kind = CommandBarItemKind::kStatus;
  std::string title;
  std::string subtitle;
  // Owning Space. For rows that act on one Space this is that Space.
  std::string space_id;
  CommandBarLocation location = CommandBarLocation::kLocal;
  // Display name of the owning Space for rows that belong to another Space
  // (kOtherSpaceTab), used for the Space badge; empty otherwise. Presentation
  // only, and produced only in kAllSpaces scope.
  std::string space_label;
  // Rendering hint only. Execute never trusts it to allow an action.
  bool pinned = false;
  bool same_profile = false;
  bool reusable = false;
  std::string route_key;
  bool enabled = true;
  CommandBarDisabledReason disabled_reason = CommandBarDisabledReason::kNone;
  // Short explanation for disabled rows. Presentation only.
  std::string disabled_explanation;
  // Page URL for open-tab and URL-suggestion rows (display and favicon
  // lookup); empty otherwise. Display only: the page cannot choose what a row
  // opens, the service resolves that from its own token table.
  std::string url;
  // Stable code of the move state this row reports ("creating", "connecting",
  // "opening", "ready", "failed", "uncertain", "cancelled"); empty for every
  // other row. Presentation of an authoritative state, never an input.
  std::string move_state;
};

// Immutable result of one query, echoed to the page with its show and query
// ids so the page can drop stale snapshots.
struct CommandBarSnapshot {
  uint64_t show_id = 0;
  uint64_t query_id = 0;
  CommandBarScope scope = CommandBarScope::kCurrentSpace;
  CommandBarMode mode = CommandBarMode::kList;
  std::vector<CommandBarItem> items;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ITEM_H_
