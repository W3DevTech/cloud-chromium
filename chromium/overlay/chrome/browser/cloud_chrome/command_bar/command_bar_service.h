// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_SERVICE_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_SERVICE_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_cloud_tabs.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_environment.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_host_interface.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_move.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_provider.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestion_source.h"

namespace cloud_chrome::command_bar {

// Per-window model of the Space-aware command bar. It owns no authority: it
// queries providers, ranks and publishes immutable snapshots, and executes a
// row only through an opaque token it resolved itself, after re-evaluating the
// lease policy on fresh facts.
//
// The service is the sole owner of scope, the show id and the query id. The
// page's Query carries no scope; scope resets to kCurrentSpace on every show.
// kAllSpaces is entered only through SetScope from the explicit All Spaces
// toggle of the open bar; it is never remembered, persisted or derived from
// page input, and background updates never change focus.
//
// Every call that carries a show id or query id is dropped when the id is not
// current, so stale asynchronous results can never repopulate or execute.
class CommandBarService {
 public:
  class Observer : public base::CheckedObserver {
   public:
    // A new snapshot for the current show. Rows are actionable only through
    // the ids in `snapshot`; any previous snapshot is superseded.
    virtual void OnItemsChanged(const CommandBarSnapshot& snapshot) = 0;
    // The show ended (or restarted) and all state was cleared. The page must
    // drop its rows, input and toggle state. Delivered while the page is still
    // alive, before the host closes.
    virtual void OnReset() = 0;
  };

  struct ExecuteResult {
    CommandBarErrorCode error = CommandBarErrorCode::kOk;
    // The row's reason when error is kRowDisabled; kNone otherwise.
    CommandBarDisabledReason disabled_reason = CommandBarDisabledReason::kNone;
  };

  explicit CommandBarService(std::unique_ptr<CommandBarEnvironment> environment);
  CommandBarService(const CommandBarService&) = delete;
  CommandBarService& operator=(const CommandBarService&) = delete;
  ~CommandBarService();

  // Installs the views host. Null detaches it (the service then cannot show).
  // The host must outlive the service or be detached first.
  void SetHost(CommandBarHostInterface* host);

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

  // Starts a show. Returns true when the bar handled the request and the caller
  // must not create a tab; false means the caller falls back to stock new tab
  // (no host, or the window is not a registered Space window). Idempotent: if
  // a bar is already showing it is focused and true is returned, without
  // starting a new show.
  bool Show();

  // Single reset point. Bumps the show id and clears scope, query, items and
  // selection, tells observers, then closes the host. Safe to call when not
  // showing.
  void Hide();

  // Called by the host when the bar closed itself (Esc, blur). Equivalent to
  // Hide() without asking the host to close again.
  void NotifyHostClosed();

  base::WeakPtr<CommandBarService> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }

  bool IsShowing() const { return showing_; }
  uint64_t show_id() const { return show_id_; }
  CommandBarScope scope() const { return scope_; }

  // Runs the query for the current show and publishes a snapshot. Returns
  // false and does nothing when `show_id` is not current or `query_id` is not
  // newer than the last accepted query. The query carries no scope.
  bool Query(uint64_t show_id, uint64_t query_id, std::string_view text);

  // Requests a scope change from the explicit All Spaces toggle. Accepted only
  // for the current show of a showing bar whose window is still a registered
  // Space window and, for kAllSpaces, only when the environment allows it
  // (never off-the-record); otherwise kScopeUnavailable (kWindowGone for an
  // unregistered window) and the scope is unchanged. A change supersedes every
  // row token, discards the cloud source of the previous scope and republishes
  // the current query's rows under the same query id. It is a pure
  // presentation change: it activates nothing and never moves focus.
  CommandBarErrorCode SetScope(uint64_t show_id, CommandBarScope scope);

  // Test only. Forces a scope without the environment checks, so tests can set
  // up the All Spaces scope before showing rows without a toggle round trip.
  // Reset on every show like the real scope. Production code must never call
  // this.
  void SetScopeForTesting(CommandBarScope scope) { scope_ = scope; }

  // Test only: rewrites the destination the service recorded for the row
  // `item_id`. The execute-time URL allowlist cannot otherwise be reached,
  // because every row is filtered when it is built; this lets a test prove the
  // second check exists and rejects. Production code must never call this.
  void OverrideTargetUrlForTesting(std::string_view item_id, std::string url) {
    auto it = targets_.find(item_id);
    if (it != targets_.end()) {
      it->second.url = std::move(url);
    }
  }

  // Test only: rewrites the "this was typed" flag the service recorded for the
  // row `item_id` (see OverrideTargetUrlForTesting). Production code must
  // never call this.
  void OverrideTargetTypedDestinationForTesting(std::string_view item_id,
                                                bool typed_destination) {
    auto it = targets_.find(item_id);
    if (it != targets_.end()) {
      it->second.typed_destination = typed_destination;
    }
  }

  // Executes the row `item_id` of the current snapshot of the current show.
  // See CommandBarErrorCode for rejection paths. On success the bar closes
  // before the effect runs, so activating another window cannot leave the bar
  // attached to a deactivated parent.
  ExecuteResult Execute(uint64_t show_id, std::string_view item_id);

 private:
  // Execute() without the usage statistics event (reported there, once, for a
  // row that ran).
  ExecuteResult ExecuteRow(uint64_t show_id, std::string_view item_id);

  // What a token resolves to. Captured at render time; the effect re-checks
  // everything it can against fresh state.
  struct RowTarget {
    CommandBarItemKind kind = CommandBarItemKind::kStatus;
    bool enabled = false;
    CommandBarDisabledReason disabled_reason = CommandBarDisabledReason::kNone;
    std::string space_id;
    int32_t tab_id = 0;
    // Suggestion rows only; resolved here, never supplied by the page.
    std::string url;
    uint32_t transition = 0;
    // `url` is an allowlisted chrome:// page that was exactly what the person
    // typed when the row was built (checked again against the query at execute).
    bool typed_destination = false;
    std::string route_space;
    std::string route_key;
    // kCloudTab rows only; resolved here, never supplied by the page.
    CloudViewerTarget cloud;
    // kMoveDestination rows only; resolved here, never supplied by the page.
    MoveDestinationRef move;
    // Identity of the row across refreshes of one query, so a token the page
    // already holds stays valid when late suggestions rebuild the list.
    std::string key;
  };

  CommandBarSnapshot BuildSnapshot(std::string_view text, bool reuse_tokens);
  // Assigns every row its opaque token (reusing `previous_tokens` for rows that
  // survive a refresh), records its target and returns the snapshot.
  CommandBarSnapshot FinishSnapshot(
      CommandBarSnapshot snapshot,
      std::vector<CommandBarRow> rows,
      const std::map<std::string, std::string>& previous_tokens);
  // Results from the show's suggestion source. Dropped unless `show_id` and
  // `query_id` are still current.
  void OnSuggestions(uint64_t show_id,
                     uint64_t query_id,
                     std::vector<CommandBarSuggestion> suggestions);
  // Results from the show's cloud tab source. Dropped unless `show_id` is
  // still current and `source_epoch` is the epoch of the live source (a scope
  // change replaces the source, so its predecessor's late results are dropped).
  void OnCloudTabs(uint64_t show_id,
                   uint64_t source_epoch,
                   CloudTabsResult result);
  // Activates a tab of another Space: re-checks scope, Space and tab, closes
  // the bar, then asks the environment to activate the Space and select the tab
  // in that Space's own window. Never moves a tab across profiles.
  ExecuteResult ExecuteOtherSpaceTab(const RowTarget& target);
  // Activates a cloud row: re-fences it against the newest cloud result, then
  // opens the cloud viewer. Sends no input.
  ExecuteResult ExecuteCloudTab(const RowTarget& target);
  // Move this tab to a Cloud Space. Entering the picker, choosing a
  // destination, retrying, cancelling and leaving all keep the bar open; none
  // of them closes a tab (the transfer closes the source tab after the
  // destination is ready, and the service has no operation to do it).
  // `exclude_tab_ids`, when given, are the tabs that existed before a tab was
  // opened for the move: the active tab must be a new one.
  ExecuteResult ExecuteEnterMove(
      const std::set<int32_t>* exclude_tab_ids = nullptr);
  // "Other devices": open the synced tab here, or open it here and enter the
  // Move picker for it.
  ExecuteResult ExecuteRemoteTab(const RowTarget& target);
  ExecuteResult ExecuteRemoteTabMove(const RowTarget& target);
  // True while the address is still in the synced snapshot of another device.
  bool HasRemoteTab(std::string_view url) const;
  ExecuteResult ExecuteStartMove(const RowTarget& target);
  ExecuteResult ExecuteMoveRetry();
  ExecuteResult ExecuteMoveCancel();
  ExecuteResult ExecuteMoveBack();
  // Back to the normal rows: stops the source's in-flight results, supersedes
  // its callbacks and republishes the list.
  void LeaveMove();
  // Results of the Move source. Dropped unless `show_id` and `move_epoch` are
  // still current and the stage still expects them.
  void OnMoveDestinations(uint64_t show_id,
                          uint64_t move_epoch,
                          MoveDestinationsResult result);
  void OnMoveProgress(uint64_t show_id,
                      uint64_t move_epoch,
                      MoveTabProgress progress);
  void StartCloudSource();
  void PublishSnapshot(CommandBarSnapshot snapshot);
  void ClearSession();
  void EndShow(bool close_host);
  ExecuteResult Reject(CommandBarErrorCode error,
                       CommandBarDisabledReason reason =
                           CommandBarDisabledReason::kNone);
  // Re-runs the last query and republishes with the same query id, so the page
  // drops tokens for rows that no longer exist.
  void Refresh();

  std::unique_ptr<CommandBarEnvironment> environment_;
  raw_ptr<CommandBarHostInterface> host_ = nullptr;
  base::ObserverList<Observer> observers_;

  std::unique_ptr<CommandBarProvider> tab_provider_;
  std::unique_ptr<CommandBarProvider> action_provider_;
  std::unique_ptr<CommandBarProvider> cloud_provider_;
  std::unique_ptr<CommandBarProvider> all_spaces_provider_;
  std::unique_ptr<CommandBarProvider> move_provider_;
  std::unique_ptr<CommandBarProvider> remote_provider_;
  // Created on Show() and destroyed when the show ends: no autocomplete
  // controller, history lookup or request outlives the bar.
  std::unique_ptr<CommandBarSuggestionSource> suggestion_source_;
  // Latest suggestions for the current query; cleared per query and per show.
  std::vector<CommandBarSuggestion> suggestions_;
  // Created on Show() only when cloud rows are on, destroyed when the show
  // ends. Its newest result is dropped with the session, so a previous show's
  // (or a previous generation's) cloud tabs are never shown.
  std::unique_ptr<CloudTabSource> cloud_source_;
  std::optional<CloudTabsResult> cloud_result_;
  // Bumped each time a cloud source is (re)started, so the callbacks of a
  // replaced source are dropped.
  uint64_t cloud_source_epoch_ = 0;

  // Created on Show() only when Move is on (the cloud rows flag), stopped and
  // destroyed when the show ends. Closing the bar never cancels a transfer the
  // server already accepted; it only stops listening.
  std::unique_ptr<MoveTabSource> move_source_;
  // The Move state rows are built from. Reset with the session.
  MoveSessionView move_;
  // Bumped whenever the Move stage changes, so callbacks of a superseded
  // listing or move are dropped.
  uint64_t move_epoch_ = 0;
  // The transfer id of the move in `move_`.
  std::string move_transfer_id_;
  // The last move this window started that is not known to be settled. It
  // outlives a show (memory only, for the life of the window) so that choosing
  // the same tab and destination again resumes the same transfer id instead of
  // creating a second move. Cleared when a report settles the move.
  //
  // The key also holds the fenced values the request carries that name a
  // runtime: the source product Space and runtime generation (the server's
  // idempotency check compares both, and a different value under the same id is
  // a TransferIdempotencyConflictError) and the destination's runtime
  // generation (a replaced destination runtime cannot resume a transfer opened
  // on the old one). Lease epochs are deliberately not part of the key: a
  // takeover changes the epoch without changing the transfer, and resuming the
  // same id under the new epoch is what the fence exists to allow.
  struct PendingMove {
    std::string transfer_id;
    int32_t tab_id = 0;
    std::string url;
    std::string destination_space_id;
    std::string source_product_space_id;
    uint64_t source_runtime_generation = 0;
    uint64_t destination_runtime_generation = 0;
  };
  std::optional<PendingMove> pending_move_;

  bool showing_ = false;
  uint64_t show_id_ = 0;
  uint64_t last_query_id_ = 0;
  std::string last_query_text_;
  CommandBarScope scope_ = CommandBarScope::kCurrentSpace;
  // Tokens of the current snapshot only; cleared with the session.
  std::map<std::string, RowTarget, std::less<>> targets_;

  base::WeakPtrFactory<CommandBarService> weak_factory_{this};
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_SERVICE_H_
