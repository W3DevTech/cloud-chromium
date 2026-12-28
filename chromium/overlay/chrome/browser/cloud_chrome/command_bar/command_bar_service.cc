// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/uuid.h"
#include "chrome/browser/cloud_chrome/command_bar/all_spaces_tab_provider.h"
#include "chrome/browser/cloud_chrome/command_bar/cloud_tab_provider.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_matching.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestions.h"
#include "chrome/browser/cloud_chrome/command_bar/local_tab_provider.h"
#include "chrome/browser/cloud_chrome/command_bar/move_tab_provider.h"
#include "chrome/browser/cloud_chrome/command_bar/remote_device_tab_provider.h"
#include "chrome/browser/cloud_chrome/command_bar/space_action_provider.h"

namespace cloud_chrome::command_bar {

namespace {

// Maps an executable row kind to the policy action it is evaluated as.
// nullopt for kinds that have no effect in this build.
std::optional<CommandBarAction> ActionForKind(CommandBarItemKind kind) {
  switch (kind) {
    case CommandBarItemKind::kOpenTab:
      return CommandBarAction::kSwitchTab;
    case CommandBarItemKind::kSpaceSwitch:
      return CommandBarAction::kSwitchSpace;
    case CommandBarItemKind::kSpaceNewLocal:
      return CommandBarAction::kNewLocalSpace;
    case CommandBarItemKind::kSuggestionUrl:
    case CommandBarItemKind::kSuggestionSearch:
      return CommandBarAction::kHumanEffect;
    case CommandBarItemKind::kCloudTab:
      return CommandBarAction::kOpenCloudViewer;
    case CommandBarItemKind::kOtherSpaceTab:
      // The bar's OWN window must still be a Space window; the target Space's
      // lease is evaluated separately in ExecuteOtherSpaceTab.
      return CommandBarAction::kSwitchTab;
    case CommandBarItemKind::kRemoteTab:
      return CommandBarAction::kHumanEffect;
    case CommandBarItemKind::kSpaceMoveTab:
    case CommandBarItemKind::kRemoteTabMove:
    case CommandBarItemKind::kMoveDestination:
    case CommandBarItemKind::kMoveRetry:
      return CommandBarAction::kMoveTabToCloud;
    case CommandBarItemKind::kMoveCancel:
    case CommandBarItemKind::kMoveBack:
      return CommandBarAction::kMoveControl;
    case CommandBarItemKind::kSpaceTakeover:
    case CommandBarItemKind::kSpaceHandback:
    case CommandBarItemKind::kSignIn:
    case CommandBarItemKind::kStatus:
      return std::nullopt;
  }
  return std::nullopt;
}

CommandBarItem MakeStatusItem(CommandBarDisabledReason reason,
                              const std::string& space_id) {
  CommandBarItem item;
  item.kind = CommandBarItemKind::kStatus;
  item.space_id = space_id;
  item.enabled = false;
  item.disabled_reason = reason;
  switch (reason) {
    case CommandBarDisabledReason::kAgentOwnsSpace:
      item.title = "An agent is controlling this Space";
      item.subtitle = "Opening new pages from the bar is paused.";
      item.disabled_explanation =
          "Take over this Space to open new pages from the bar.";
      break;
    case CommandBarDisabledReason::kRuntimeReplaced:
      item.title = "This Space's runtime was replaced";
      item.subtitle = "Opening new pages from the bar is paused.";
      item.disabled_explanation =
          "It resumes when the new control lease is applied or the old one "
          "expires.";
      break;
    case CommandBarDisabledReason::kLeaseExpired:
      item.title = "This Space's control lease expired";
      item.subtitle = "Opening new pages from the bar is paused.";
      item.disabled_explanation =
          "It resumes when a new control lease is applied.";
      break;
    default:
      // Every other reason belongs to rows built elsewhere (actions, cloud).
      break;
  }
  return item;
}

}  // namespace

CommandBarService::CommandBarService(
    std::unique_ptr<CommandBarEnvironment> environment)
    : environment_(std::move(environment)),
      tab_provider_(std::make_unique<LocalTabProvider>()),
      action_provider_(std::make_unique<SpaceActionProvider>()),
      cloud_provider_(std::make_unique<CloudTabProvider>()),
      all_spaces_provider_(std::make_unique<AllSpacesTabProvider>()),
      move_provider_(std::make_unique<MoveTabProvider>()),
      remote_provider_(std::make_unique<RemoteDeviceTabProvider>()) {}

CommandBarService::~CommandBarService() = default;

void CommandBarService::SetHost(CommandBarHostInterface* host) {
  host_ = host;
}

void CommandBarService::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void CommandBarService::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

bool CommandBarService::Show() {
  if (!host_) {
    return false;
  }
  if (showing_) {
    if (host_->IsShowing()) {
      host_->Focus();
      return true;
    }
    // The service believes a bar is open but the host has none (it closed or
    // never appeared without telling us). Forget that show and start a new one
    // instead of swallowing every later command on a bar nobody can see.
    EndShow(/*close_host=*/false);
  }
  // An unregistered or destroyed window is never treated as a plain local
  // Space; the caller keeps stock new-tab behavior there.
  if (!environment_->GetCurrentSpaceId()) {
    return false;
  }
  // Every show starts from a clean slate: scope off, empty query, no rows.
  ClearSession();
  showing_ = true;
  suggestion_source_ = environment_->CreateSuggestionSource();
  // Null when Move is off: no Move row and no explanation. The source is not
  // asked for anything until the user opens the Move picker.
  move_source_ = environment_->CreateMoveTabSource();
  if (!host_->Show()) {
    // Nothing was presented. Roll the show back completely so the service
    // does not believe a bar is open, and let the caller create a stock tab
    // rather than swallowing the command.
    EndShow(/*close_host=*/false);
    return false;
  }
  StartCloudSource();
  return true;
}

void CommandBarService::StartCloudSource() {
  // Null when cloud rows are off: no source, no rows, no explanation.
  cloud_source_ = environment_->CreateCloudTabSource();
  if (!cloud_source_) {
    return;
  }
  // The request is built from fresh facts and names only the window's own
  // product Space. The source may call back synchronously.
  const CommandBarLeaseFacts facts = environment_->GetLeaseFacts();
  CloudTabsRequest request;
  if (facts.binding) {
    request.current_product_space_id = facts.binding->product_space_id;
    request.current_runtime_generation = facts.binding->runtime_generation;
  }
  request.scope = scope_;
  cloud_source_->Start(
      request, base::BindRepeating(&CommandBarService::OnCloudTabs,
                                   weak_factory_.GetWeakPtr(), show_id_,
                                   ++cloud_source_epoch_));
}

void CommandBarService::OnCloudTabs(uint64_t show_id,
                                    uint64_t source_epoch,
                                    CloudTabsResult result) {
  if (!showing_ || show_id != show_id_ ||
      source_epoch != cloud_source_epoch_) {
    return;
  }
  cloud_result_ = std::move(result);
  // Before the first query there is nothing published to refresh; the first
  // query reads the stored result.
  if (last_query_id_ > 0) {
    Refresh();
  }
}

void CommandBarService::ClearSession() {
  ++show_id_;
  last_query_id_ = 0;
  last_query_text_.clear();
  scope_ = CommandBarScope::kCurrentSpace;
  suggestions_.clear();
  cloud_result_.reset();
  targets_.clear();
  // Leave the Move picker. pending_move_ is deliberately kept: it is the memory
  // that lets a later show resume the same transfer id.
  move_ = MoveSessionView();
  ++move_epoch_;
  move_transfer_id_.clear();
}

void CommandBarService::Hide() {
  EndShow(/*close_host=*/true);
}

void CommandBarService::NotifyHostClosed() {
  EndShow(/*close_host=*/false);
}

void CommandBarService::EndShow(bool close_host) {
  if (!showing_) {
    return;
  }
  // Clear first so that anything reacting to OnReset or to the host closing
  // sees a bar that is already over and cannot re-enter an old show.
  showing_ = false;
  if (suggestion_source_) {
    suggestion_source_->Stop();
    suggestion_source_.reset();
  }
  if (cloud_source_) {
    cloud_source_->Stop();
    cloud_source_.reset();
  }
  if (move_source_) {
    // Stops listening only; a transfer the server accepted is not cancelled.
    move_source_->Stop();
    move_source_.reset();
  }
  ClearSession();
  for (Observer& observer : observers_) {
    observer.OnReset();
  }
  if (close_host && host_) {
    host_->Hide();
  }
}

bool CommandBarService::Query(uint64_t show_id,
                              uint64_t query_id,
                              std::string_view text) {
  if (!showing_ || show_id != show_id_ || query_id <= last_query_id_) {
    return false;
  }
  last_query_id_ = query_id;
  last_query_text_ = std::string(text);
  suggestions_.clear();
  if (suggestion_source_) {
    // Supersede the previous query before publishing, so none of its results
    // can arrive for this one.
    suggestion_source_->Stop();
  }
  CommandBarSnapshot snapshot = BuildSnapshot(text, /*reuse_tokens=*/false);
  snapshot.query_id = query_id;
  PublishSnapshot(std::move(snapshot));

  // Suggestions are only for a typed query: an empty query shows open tabs
  // and actions, never zero-suggest. The source may call back synchronously,
  // which is why the plain snapshot above was published first.
  if (suggestion_source_ && move_.stage == MoveSessionView::Stage::kNone &&
      !CommandBarQuery(text).empty()) {
    suggestion_source_->Start(
        text, base::BindRepeating(&CommandBarService::OnSuggestions,
                                  weak_factory_.GetWeakPtr(), show_id_,
                                  query_id));
  }
  return true;
}

void CommandBarService::OnSuggestions(
    uint64_t show_id,
    uint64_t query_id,
    std::vector<CommandBarSuggestion> suggestions) {
  if (!showing_ || show_id != show_id_ || query_id != last_query_id_) {
    return;
  }
  suggestions_ = std::move(suggestions);
  Refresh();
}

CommandBarErrorCode CommandBarService::SetScope(uint64_t show_id,
                                                CommandBarScope scope) {
  if (!showing_ || show_id != show_id_) {
    return CommandBarErrorCode::kScopeUnavailable;
  }
  if (!environment_->GetCurrentSpaceId()) {
    return CommandBarErrorCode::kWindowGone;
  }
  if (scope == scope_) {
    return CommandBarErrorCode::kOk;
  }
  if (scope == CommandBarScope::kAllSpaces &&
      !environment_->CanListAllSpaces()) {
    return CommandBarErrorCode::kScopeUnavailable;
  }
  scope_ = scope;
  // The previous scope's cloud data is discarded, not hidden: turning the
  // toggle off drops other Spaces' cloud tabs from memory, and turning it on
  // asks the source again with the new scope. Suggestions belong to the
  // window's own profile and are scope independent.
  if (cloud_source_) {
    cloud_source_->Stop();
  }
  cloud_result_.reset();
  StartCloudSource();
  // Republish the current query's rows under the same query id with fresh
  // tokens, so every token of the previous scope (including other Spaces' tab
  // rows) stops resolving. Before the first query nothing is published yet.
  // This only changes what is listed: nothing is activated and no focus moves.
  if (last_query_id_ > 0) {
    CommandBarSnapshot snapshot =
        BuildSnapshot(last_query_text_, /*reuse_tokens=*/false);
    snapshot.query_id = last_query_id_;
    PublishSnapshot(std::move(snapshot));
  }
  return CommandBarErrorCode::kOk;
}

CommandBarSnapshot CommandBarService::BuildSnapshot(std::string_view text,
                                                    bool reuse_tokens) {
  // Tokens of rows that survive a refresh keep their id; a new query always
  // gets fresh ids so every older token is superseded.
  std::map<std::string, std::string> previous_tokens;
  if (reuse_tokens) {
    for (const auto& [id, target] : targets_) {
      previous_tokens[target.key] = id;
    }
  }
  targets_.clear();

  CommandBarSnapshot snapshot;
  snapshot.show_id = show_id_;
  snapshot.scope = scope_;
  snapshot.mode = move_.stage == MoveSessionView::Stage::kNone
                      ? CommandBarMode::kList
                      : CommandBarMode::kMoveToCloud;

  const std::optional<std::string> current_space =
      environment_->GetCurrentSpaceId();
  if (!current_space) {
    // The window is no longer a Space window: offer nothing.
    return snapshot;
  }

  const CommandBarLeaseFacts facts = environment_->GetLeaseFacts();
  const CommandBarQuery query(text);
  // Fresh Move facts for every build. Without a source there is no Move state
  // at all, and the provider produces nothing.
  move_.source_present = !!move_source_;
  move_.source_available = move_source_ && move_source_->IsAvailable();
  move_.current_tab.reset();
  if (move_source_) {
    if (std::optional<CommandBarEnvironment::OpenTab> tab =
            environment_->GetCurrentTab()) {
      move_.current_tab = MoveSourceTab{
          .tab_id = tab->tab_id, .title = tab->title, .url = tab->url};
    }
  }
  const CommandBarProviderContext context{
      .environment = environment_.get(),
      .facts = &facts,
      .current_space_id = &*current_space,
      .scope = scope_,
      .query = &query,
      .cloud_tabs = cloud_result_ ? &*cloud_result_ : nullptr,
      .move = move_source_ ? &move_ : nullptr,
      .typed_text = text,
  };

  std::vector<CommandBarRow> rows;
  if (move_.stage != MoveSessionView::Stage::kNone) {
    // The Move picker replaces the normal rows: no tabs, Spaces, suggestions
    // or cloud tabs are produced, so nothing else can be activated from it.
    rows = move_provider_->Provide(context);
    return FinishSnapshot(std::move(snapshot), std::move(rows),
                          previous_tokens);
  }
  rows = tab_provider_->Provide(context);
  // Other Spaces' tabs follow this Space's own tabs. The provider returns
  // nothing unless the explicit All Spaces toggle set the scope.
  for (CommandBarRow& row : all_spaces_provider_->Provide(context)) {
    rows.push_back(std::move(row));
  }
  // Cloud tab rows follow the open tabs; cloud status rows go last, so they
  // never steal the first-row selection.
  std::vector<CommandBarRow> cloud_status_rows;
  for (CommandBarRow& row : cloud_provider_->Provide(context)) {
    if (row.item.kind == CommandBarItemKind::kStatus) {
      cloud_status_rows.push_back(std::move(row));
    } else {
      rows.push_back(std::move(row));
    }
  }
  std::vector<CommandBarRow> action_rows = action_provider_->Provide(context);
  // Rules can only rank a browser-issued exact address. Never offer an
  // autocomplete completion, search, internal page or remote runtime.
  if (!facts.binding && environment_->GetCurrentTab() &&
      CommandBarLeasePolicy::Evaluate(facts, CommandBarAction::kHumanEffect)
          .allowed) {
    if (text.empty()) {
      for (auto& row : action_rows) {
        if (row.item.kind == CommandBarItemKind::kSpaceSwitch) {
          row.item.route_key = environment_->RouteKey(row.item.space_id);
        }
      }
    } else if (IsAllowedSuggestionUrl(text)) {
      for (const auto& space : environment_->ListSpaces()) {
        if (space.space_id == *current_space) {
          continue;
        }
        auto key = environment_->RouteKey(space.space_id);
        if (key.empty()) {
          continue;
        }
        CommandBarRow row;
        row.item.kind = CommandBarItemKind::kSuggestionUrl;
        row.item.space_id = *current_space;
        row.item.route_key = std::move(key);
        row.item.title = "Open in " + (space.display_name.empty()
                                          ? std::string("Untitled Space")
                                          : space.display_name);
        row.item.subtitle = std::string(text);
        row.item.url = row.item.subtitle;
        row.url = row.item.url;
        row.route_space = space.space_id;
        rows.push_back(std::move(row));
      }
    }
  }
  // The Move entry row is an action: it ranks with the Space actions.
  for (CommandBarRow& row : move_provider_->Provide(context)) {
    action_rows.push_back(std::move(row));
  }
  std::stable_sort(action_rows.begin(), action_rows.end(),
                   [](const CommandBarRow& a, const CommandBarRow& b) {
                     return a.score < b.score;
                   });
  for (CommandBarRow& row : action_rows) {
    rows.push_back(std::move(row));
  }

  // Other devices' tabs ("Other devices") follow the actions: they are only a
  // shortcut to something another device has open.
  for (CommandBarRow& row : remote_provider_->Provide(context)) {
    rows.push_back(std::move(row));
  }

  // Autocomplete suggestions rank after tabs and actions; the order within
  // them is the autocomplete ranking.
  for (CommandBarRow& row : BuildSuggestionRows(suggestions_, context)) {
    rows.push_back(std::move(row));
  }

  // An explained state when the lease policy denies human effects in this
  // Space. It goes last so it never steals the first-row selection.
  const CommandBarLeaseDecision decision =
      CommandBarLeasePolicy::Evaluate(facts, CommandBarAction::kHumanEffect);
  if (!decision.allowed &&
      decision.error == CommandBarErrorCode::kRowDisabled) {
    CommandBarRow status;
    status.item = MakeStatusItem(decision.reason, *current_space);
    rows.push_back(std::move(status));
  }
  for (CommandBarRow& row : cloud_status_rows) {
    rows.push_back(std::move(row));
  }

  return FinishSnapshot(std::move(snapshot), std::move(rows), previous_tokens);
}

CommandBarSnapshot CommandBarService::FinishSnapshot(
    CommandBarSnapshot snapshot,
    std::vector<CommandBarRow> rows,
    const std::map<std::string, std::string>& previous_tokens) {
  for (CommandBarRow& row : rows) {
    const std::string key = base::StrCat(
        {base::NumberToString(static_cast<int>(row.item.kind)), "|",
         row.item.space_id, "|", base::NumberToString(row.tab_id), "|", row.url,
         "|", row.cloud.page_id, "|",
         base::NumberToString(row.cloud.runtime_generation), "|",
         row.item.title, "|", row.item.route_key});
    auto previous = previous_tokens.find(key);
    if (previous != previous_tokens.end() &&
        !targets_.contains(previous->second)) {
      row.item.id = previous->second;
    } else {
      row.item.id = base::Uuid::GenerateRandomV4().AsLowercaseString();
    }
    targets_[row.item.id] = RowTarget{
        .kind = row.item.kind,
        .enabled = row.item.enabled,
        .disabled_reason = row.item.disabled_reason,
        .space_id = row.item.space_id,
        .tab_id = row.tab_id,
        .url = row.url,
        .transition = row.transition,
        .typed_destination = row.typed_destination,
        .route_space = row.route_space,
        .route_key = row.item.route_key,
        .cloud = row.cloud,
        .move = row.move,
        .key = key,
    };
    snapshot.items.push_back(std::move(row.item));
  }
  return snapshot;
}

void CommandBarService::PublishSnapshot(CommandBarSnapshot snapshot) {
  for (Observer& observer : observers_) {
    observer.OnItemsChanged(snapshot);
  }
}

void CommandBarService::Refresh() {
  if (!showing_) {
    return;
  }
  CommandBarSnapshot snapshot =
      BuildSnapshot(last_query_text_, /*reuse_tokens=*/true);
  snapshot.query_id = last_query_id_;
  PublishSnapshot(std::move(snapshot));
}

CommandBarService::ExecuteResult CommandBarService::Reject(
    CommandBarErrorCode error,
    CommandBarDisabledReason reason) {
  return ExecuteResult{.error = error, .disabled_reason = reason};
}

CommandBarService::ExecuteResult CommandBarService::Execute(
    uint64_t show_id,
    std::string_view item_id) {
  ExecuteResult result = ExecuteRow(show_id, item_id);
  if (result.error == CommandBarErrorCode::kOk) {
    // Usage statistics, if the person agreed: that an action was chosen, never
    // which row or what was typed.
    analytics::Record(analytics::Event::kCommandBarUsed);
  }
  return result;
}

CommandBarService::ExecuteResult CommandBarService::ExecuteRow(
    uint64_t show_id,
    std::string_view item_id) {
  if (!showing_ || show_id != show_id_) {
    return Reject(CommandBarErrorCode::kInvalidItem);
  }
  auto it = targets_.find(item_id);
  if (it == targets_.end()) {
    return Reject(CommandBarErrorCode::kInvalidItem);
  }
  // Copy: Hide() below clears the token map.
  const RowTarget target = it->second;

  // A row rendered disabled never runs, and its rendered flag is never the
  // thing that allows an action: policy is re-evaluated below on fresh facts.
  const std::optional<CommandBarAction> action = ActionForKind(target.kind);
  if (!target.enabled || !action) {
    return Reject(CommandBarErrorCode::kRowDisabled, target.disabled_reason);
  }

  const CommandBarLeaseDecision decision =
      CommandBarLeasePolicy::Evaluate(environment_->GetLeaseFacts(), *action);
  if (!decision.allowed) {
    if (decision.error == CommandBarErrorCode::kWindowGone) {
      Hide();
    } else if (*action == CommandBarAction::kMoveTabToCloud) {
      // The strong check failed on fresh facts: show the rows as the policy
      // now sees them instead of leaving a stale enabled row.
      Refresh();
    }
    return Reject(decision.error, decision.reason);
  }

  switch (target.kind) {
    case CommandBarItemKind::kOpenTab: {
      // The tab belongs to the Space the snapshot was rendered for; if the
      // window now resolves to a different Space (or none), do nothing.
      const std::optional<std::string> current =
          environment_->GetCurrentSpaceId();
      if (!current || *current != target.space_id) {
        Hide();
        return Reject(CommandBarErrorCode::kWindowGone);
      }
      if (!environment_->HasTab(target.tab_id)) {
        Refresh();
        return Reject(CommandBarErrorCode::kTargetGone);
      }
      // Close the bar first, then activate: activating another window would
      // otherwise deactivate the bar's parent mid-sequence.
      Hide();
      if (!environment_->ActivateTab(target.tab_id)) {
        return Reject(CommandBarErrorCode::kTargetGone);
      }
      return ExecuteResult{};
    }
    case CommandBarItemKind::kSpaceSwitch: {
      if (!environment_->HasSpace(target.space_id)) {
        Refresh();
        return Reject(CommandBarErrorCode::kTargetGone);
      }
      Hide();
      if (!environment_->ActivateSpace(target.space_id)) {
        // Removed between HasSpace and now, or the Space service is gone. The
        // bar is already closed (activation must follow the close), so there
        // is no row to show it on; the page is told, not given a false OK.
        return Reject(CommandBarErrorCode::kTargetGone);
      }
      return ExecuteResult{};
    }
    case CommandBarItemKind::kSpaceNewLocal: {
      if (!environment_->CanCreateLocalSpace()) {
        return Reject(CommandBarErrorCode::kRowDisabled);
      }
      Hide();
      environment_->CreateLocalSpace();
      return ExecuteResult{};
    }
    case CommandBarItemKind::kSuggestionUrl:
    case CommandBarItemKind::kSuggestionSearch: {
      // Policy P1 was evaluated above on fresh facts. The destination was
      // filtered when the row was built and is checked again here: the
      // allowlist applies at render and at execute.
      // A chrome:// destination runs only when it is on the allowlist and is
      // still exactly what the person typed in the current query.
      const bool typed_internal =
          target.typed_destination &&
          IsAllowedTypedInternalDestination(target.url, last_query_text_);
      if (!typed_internal && !IsAllowedSuggestionUrl(target.url)) {
        return Reject(CommandBarErrorCode::kBlockedUrl);
      }
      // The snapshot was rendered for one Space; if the window now resolves
      // to a different Space (or none), open nothing.
      const std::optional<std::string> current =
          environment_->GetCurrentSpaceId();
      if (!current || *current != target.space_id) {
        Hide();
        return Reject(CommandBarErrorCode::kWindowGone);
      }
      if (!target.route_space.empty()) {
        if (target.url != last_query_text_ || !IsAllowedSuggestionUrl(target.url) ||
            environment_->GetLeaseFacts().binding ||
            !environment_->GetCurrentTab() || target.route_key.empty() ||
            environment_->RouteKey(target.route_space) != target.route_key) {
          return Reject(CommandBarErrorCode::kBlockedUrl);
        }
        Hide();
        if (!environment_->OpenRoute(target.route_space, target.route_key,
                                     target.url)) {
          return Reject(CommandBarErrorCode::kWindowGone);
        }
        return ExecuteResult{};
      }
      // Close first, then navigate, so the new tab takes focus from a closed
      // bar rather than racing its dismissal.
      Hide();
      if (!environment_->OpenUrlInNewTab(target.url, target.transition,
                                         typed_internal)) {
        return Reject(CommandBarErrorCode::kWindowGone);
      }
      return ExecuteResult{};
    }
    case CommandBarItemKind::kCloudTab:
      return ExecuteCloudTab(target);
    case CommandBarItemKind::kRemoteTab:
      return ExecuteRemoteTab(target);
    case CommandBarItemKind::kRemoteTabMove:
      return ExecuteRemoteTabMove(target);
    case CommandBarItemKind::kOtherSpaceTab:
      return ExecuteOtherSpaceTab(target);
    case CommandBarItemKind::kSpaceMoveTab:
      return ExecuteEnterMove();
    case CommandBarItemKind::kMoveDestination:
      return ExecuteStartMove(target);
    case CommandBarItemKind::kMoveRetry:
      return ExecuteMoveRetry();
    case CommandBarItemKind::kMoveCancel:
      return ExecuteMoveCancel();
    case CommandBarItemKind::kMoveBack:
      return ExecuteMoveBack();
    case CommandBarItemKind::kSpaceTakeover:
    case CommandBarItemKind::kSpaceHandback:
    case CommandBarItemKind::kSignIn:
    case CommandBarItemKind::kStatus:
      break;
  }
  return Reject(CommandBarErrorCode::kRowDisabled, target.disabled_reason);
}

CommandBarService::ExecuteResult CommandBarService::ExecuteOtherSpaceTab(
    const RowTarget& target) {
  // Other Spaces' rows exist only under the explicit toggle, and the token
  // table is rebuilt whenever it changes, so this cannot normally fail; it is
  // checked anyway because the effect must never run in the default scope.
  if (scope_ != CommandBarScope::kAllSpaces) {
    return Reject(CommandBarErrorCode::kInvalidItem);
  }
  if (!environment_->HasSpace(target.space_id) ||
      !environment_->HasOtherSpaceTab(target.space_id, target.tab_id)) {
    Refresh();
    return Reject(CommandBarErrorCode::kTargetGone);
  }
  // The TARGET Space's lease, on fresh facts (the row may have been rendered
  // before it changed): an agent-owned, expired or runtime-replaced target
  // refuses, whatever the current Space's lease is. The bar stays open and the
  // rows are rebuilt so the user sees the reason.
  const CommandBarLeaseDecision target_decision =
      CommandBarLeasePolicy::Evaluate(
          environment_->GetLeaseFactsForSpace(target.space_id),
          CommandBarAction::kSwitchOtherSpaceTab);
  if (!target_decision.allowed) {
    Refresh();
    if (target_decision.error == CommandBarErrorCode::kWindowGone) {
      return Reject(CommandBarErrorCode::kTargetGone);
    }
    return Reject(target_decision.error, target_decision.reason);
  }
  // Close first, then activate: ActivateSpace activates another window, which
  // would otherwise deactivate the bar's parent mid-sequence. Hide() also
  // resets the scope, so the toggle never survives the selection.
  Hide();
  if (!environment_->ActivateOtherSpaceTab(target.space_id, target.tab_id)) {
    return Reject(CommandBarErrorCode::kTargetGone);
  }
  return ExecuteResult{};
}

CommandBarService::ExecuteResult CommandBarService::ExecuteCloudTab(
    const RowTarget& target) {
  // Re-fence against the newest cloud result, not the one the row was
  // rendered from: the listing may have been replaced since.
  const CloudSpaceListing* listing = nullptr;
  if (cloud_result_ && cloud_result_->status == CloudTabsStatus::kOk) {
    for (const CloudSpaceListing& candidate : cloud_result_->spaces) {
      if (candidate.space_id == target.cloud.space_id) {
        listing = &candidate;
        break;
      }
    }
  }
  if (!listing) {
    Refresh();
    return Reject(CommandBarErrorCode::kTargetGone);
  }
  // The Space moved to another runtime generation since the row was rendered.
  if (listing->requested_runtime_generation !=
      target.cloud.runtime_generation) {
    Refresh();
    return Reject(CommandBarErrorCode::kRowDisabled,
                  CommandBarDisabledReason::kRuntimeReplaced);
  }
  // The page must still be listed at the target's generation and open, and its
  // runtime and viewer must still allow opening it (a stopped runtime, or a
  // viewer that is now reconnecting or expired, denies exactly as the row
  // would render).
  const CloudTab* tab = nullptr;
  for (const CloudTab& candidate : listing->tabs) {
    if (candidate.page_id == target.cloud.page_id && candidate.open &&
        candidate.space_id == listing->space_id &&
        candidate.runtime_generation == target.cloud.runtime_generation) {
      tab = &candidate;
      break;
    }
  }
  if (!tab) {
    Refresh();
    return Reject(CommandBarErrorCode::kTargetGone);
  }
  if (listing->runtime_state != CloudRuntimeState::kActive) {
    Refresh();
    return Reject(CommandBarErrorCode::kRowDisabled,
                  listing->runtime_state == CloudRuntimeState::kFailed
                      ? CommandBarDisabledReason::kCloudRuntimeFailed
                      : CommandBarDisabledReason::kCloudRuntimeStopped);
  }
  if (tab->viewer_state == CloudViewerState::kExpired ||
      tab->viewer_state == CloudViewerState::kReconnecting) {
    Refresh();
    return Reject(CommandBarErrorCode::kRowDisabled,
                  tab->viewer_state == CloudViewerState::kExpired
                      ? CommandBarDisabledReason::kCloudViewerExpired
                      : CommandBarDisabledReason::kCloudViewerReconnecting);
  }
  if (!environment_->CanOpenCloudViewer()) {
    return Reject(CommandBarErrorCode::kRowDisabled,
                  CommandBarDisabledReason::kCloudViewerUnavailable);
  }
  // Close first, then hand over to the viewer, as for every other effect. The
  // service sends no input and waits for nothing here: the viewer accepts no
  // input before its own surface and frame handshake completes.
  const CloudViewerTarget viewer_target{
      .space_id = tab->space_id,
      .page_id = tab->page_id,
      .runtime_generation = tab->runtime_generation,
      .document_generation = tab->document_generation,
  };
  Hide();
  if (!environment_->OpenCloudViewer(viewer_target)) {
    return Reject(CommandBarErrorCode::kTargetGone);
  }
  return ExecuteResult{};
}

namespace {

// How far a move has got, for ignoring a late report that would move the
// shown state backwards. Failure, uncertainty and cancellation are outcomes,
// not progress, and always rank last.
int MoveRank(MoveTabState state) {
  switch (state) {
    case MoveTabState::kCreating:
      return 0;
    case MoveTabState::kConnecting:
      return 1;
    case MoveTabState::kOpening:
      return 2;
    case MoveTabState::kReady:
      return 3;
    case MoveTabState::kFailed:
    case MoveTabState::kUncertain:
    case MoveTabState::kCancelled:
      return 4;
  }
  return 4;
}

}  // namespace

bool CommandBarService::HasRemoteTab(std::string_view url) const {
  for (const CommandBarEnvironment::RemoteDeviceTab& tab :
       environment_->ListRemoteDeviceTabs()) {
    if (tab.url == url) {
      return true;
    }
  }
  return false;
}

CommandBarService::ExecuteResult CommandBarService::ExecuteRemoteTab(
    const RowTarget& target) {
  // The allowlist applies at render and at execute, as for suggestions.
  if (!IsAllowedSuggestionUrl(target.url)) {
    return Reject(CommandBarErrorCode::kBlockedUrl);
  }
  // The snapshot was rendered for one Space; if the window now resolves to a
  // different Space (or none), open nothing.
  const std::optional<std::string> current = environment_->GetCurrentSpaceId();
  if (!current || *current != target.space_id) {
    Hide();
    return Reject(CommandBarErrorCode::kWindowGone);
  }
  // The other device's tab may be gone since the row was rendered (signed out,
  // "Sync open tabs" turned off, or a newer snapshot without it).
  if (!HasRemoteTab(target.url)) {
    Refresh();
    return Reject(CommandBarErrorCode::kTargetGone);
  }
  // Close first, then open, so the new tab takes focus from a closed bar.
  Hide();
  if (!environment_->OpenUrlInNewTab(target.url, target.transition,
                                     /*typed_internal_page=*/false)) {
    return Reject(CommandBarErrorCode::kWindowGone);
  }
  return ExecuteResult{};
}

CommandBarService::ExecuteResult CommandBarService::ExecuteRemoteTabMove(
    const RowTarget& target) {
  if (!move_source_ || move_.stage != MoveSessionView::Stage::kNone) {
    return Reject(CommandBarErrorCode::kInvalidItem);
  }
  if (!IsAllowedSuggestionUrl(target.url) || !IsMovableUrl(target.url)) {
    return Reject(CommandBarErrorCode::kBlockedUrl);
  }
  // Everything the Move picker needs is checked before a tab is opened, so a
  // move that cannot start does not leave a tab behind.
  if (!move_source_->IsAvailable()) {
    Refresh();
    return Reject(CommandBarErrorCode::kRowDisabled,
                  CommandBarDisabledReason::kMoveUnavailable);
  }
  const std::optional<std::string> current = environment_->GetCurrentSpaceId();
  if (!current || *current != target.space_id) {
    Hide();
    return Reject(CommandBarErrorCode::kWindowGone);
  }
  if (!environment_->GetLeaseFacts().binding) {
    Refresh();
    return Reject(CommandBarErrorCode::kRowDisabled,
                  CommandBarDisabledReason::kNotPaired);
  }
  if (!HasRemoteTab(target.url)) {
    Refresh();
    return Reject(CommandBarErrorCode::kTargetGone);
  }
  // Open it here first: the move reopens an address of a tab of this window.
  // The bar stays open for the picker, so it is given focus back after the
  // new tab took it.
  std::set<int32_t> existing;
  for (const CommandBarEnvironment::OpenTab& tab :
       environment_->ListOpenTabs()) {
    existing.insert(tab.tab_id);
  }
  if (!environment_->OpenUrlInNewTab(target.url, target.transition,
                                     /*typed_internal_page=*/false)) {
    return Reject(CommandBarErrorCode::kWindowGone);
  }
  if (host_ && host_->IsShowing()) {
    host_->Focus();
  }
  return ExecuteEnterMove(&existing);
}

CommandBarService::ExecuteResult CommandBarService::ExecuteEnterMove(
    const std::set<int32_t>* exclude_tab_ids) {
  if (!move_source_ || move_.stage != MoveSessionView::Stage::kNone) {
    return Reject(CommandBarErrorCode::kInvalidItem);
  }
  // A build that cannot move anything renders the row disabled; this is the
  // execute-time guard for the same fact.
  if (!move_source_->IsAvailable()) {
    Refresh();
    return Reject(CommandBarErrorCode::kRowDisabled,
                  CommandBarDisabledReason::kMoveUnavailable);
  }
  // The strong lease check ran in Execute() on fresh facts. The tab is read
  // fresh as well: the user may have navigated since the row was rendered.
  const std::optional<CommandBarEnvironment::OpenTab> tab =
      environment_->GetCurrentTab();
  const CommandBarLeaseFacts facts = environment_->GetLeaseFacts();
  if (!tab || !IsMovableUrl(tab->url)) {
    Refresh();
    return Reject(CommandBarErrorCode::kRowDisabled,
                  CommandBarDisabledReason::kMoveNoEligibleTab);
  }
  // The tab just opened for an Other devices row must be the active one; if
  // the window shows an older tab instead, nothing of the user's is moved.
  if (exclude_tab_ids && exclude_tab_ids->contains(tab->tab_id)) {
    Refresh();
    return Reject(CommandBarErrorCode::kTargetGone);
  }
  if (!facts.binding) {
    Refresh();
    return Reject(CommandBarErrorCode::kRowDisabled,
                  CommandBarDisabledReason::kNotPaired);
  }

  move_.stage = MoveSessionView::Stage::kPicking;
  move_.tab = MoveSourceTab{
      .tab_id = tab->tab_id, .title = tab->title, .url = tab->url};
  move_.destinations_loaded = false;
  move_.destinations = MoveDestinationsResult();
  move_.progress = MoveTabProgress();
  move_.retrying = false;
  move_.cancelling = false;
  ++move_epoch_;
  // The typed text found this row; it must not filter the destinations. The
  // page clears its input when it sees the mode change.
  last_query_text_.clear();
  suggestions_.clear();
  if (suggestion_source_) {
    suggestion_source_->Stop();
  }
  // Publish the picker first, then ask for destinations: the source may call
  // back synchronously and republish.
  Refresh();
  MoveDestinationsRequest request;
  request.source_product_space_id = facts.binding->product_space_id;
  move_source_->ListDestinations(
      request, base::BindOnce(&CommandBarService::OnMoveDestinations,
                              weak_factory_.GetWeakPtr(), show_id_,
                              move_epoch_));
  return ExecuteResult{};
}

void CommandBarService::OnMoveDestinations(uint64_t show_id,
                                           uint64_t move_epoch,
                                           MoveDestinationsResult result) {
  if (!showing_ || show_id != show_id_ || move_epoch != move_epoch_ ||
      move_.stage != MoveSessionView::Stage::kPicking) {
    return;
  }
  move_.destinations = std::move(result);
  move_.destinations_loaded = true;
  Refresh();
}

CommandBarService::ExecuteResult CommandBarService::ExecuteStartMove(
    const RowTarget& target) {
  if (!move_source_ || move_.stage != MoveSessionView::Stage::kPicking ||
      !move_.destinations_loaded ||
      move_.destinations.status != MoveDestinationsStatus::kOk) {
    return Reject(CommandBarErrorCode::kInvalidItem);
  }
  const CommandBarLeaseFacts facts = environment_->GetLeaseFacts();
  if (!facts.binding || !facts.lease) {
    Refresh();
    return Reject(CommandBarErrorCode::kRowDisabled,
                  facts.binding ? CommandBarDisabledReason::kLeaseExpired
                                : CommandBarDisabledReason::kNotPaired);
  }

  // The destination must still be in the newest listing at the generation and
  // epoch the row showed; the Space the window itself is paired with is never
  // a destination.
  const MoveDestination* destination = nullptr;
  for (const MoveDestination& candidate : move_.destinations.destinations) {
    if (candidate.space_id == target.move.space_id && candidate.cloud &&
        candidate.space_id != facts.binding->product_space_id) {
      destination = &candidate;
      break;
    }
  }
  if (!destination ||
      destination->runtime_generation != target.move.runtime_generation ||
      destination->lease_epoch != target.move.epoch) {
    Refresh();
    return Reject(CommandBarErrorCode::kTargetGone);
  }
  // The destination rule is re-evaluated now: a lease can expire between the
  // render and the click.
  const CommandBarDisabledReason destination_reason =
      EvaluateMoveDestination(*destination, facts.now);
  if (destination_reason != CommandBarDisabledReason::kNone) {
    Refresh();
    return Reject(CommandBarErrorCode::kRowDisabled, destination_reason);
  }

  // The tab must still be the one the picker offered, at the address the user
  // saw. A tab that navigated or closed is never moved or its stale URL sent.
  const std::optional<CommandBarEnvironment::OpenTab> tab =
      environment_->GetCurrentTab();
  if (!tab || tab->tab_id != move_.tab.tab_id || tab->url != move_.tab.url ||
      !IsMovableUrl(tab->url)) {
    LeaveMove();
    return Reject(CommandBarErrorCode::kTargetGone);
  }

  // Choosing the same tab and destination again resumes the same transfer; a
  // different choice is a new move with a new id.
  std::string transfer_id;
  if (pending_move_ && pending_move_->tab_id == move_.tab.tab_id &&
      pending_move_->url == move_.tab.url &&
      pending_move_->destination_space_id == destination->space_id &&
      pending_move_->source_product_space_id ==
          facts.binding->product_space_id &&
      pending_move_->source_runtime_generation ==
          facts.lease->runtime_generation &&
      pending_move_->destination_runtime_generation ==
          destination->runtime_generation) {
    transfer_id = pending_move_->transfer_id;
  } else {
    // Includes a source or destination runtime that was replaced since the
    // old id was created: that id can no longer be resumed with these fenced
    // values, so the choice is a new move.
    transfer_id = base::Uuid::GenerateRandomV4().AsLowercaseString();
    pending_move_ = PendingMove{
        .transfer_id = transfer_id,
        .tab_id = move_.tab.tab_id,
        .url = move_.tab.url,
        .destination_space_id = destination->space_id,
        .source_product_space_id = facts.binding->product_space_id,
        .source_runtime_generation = facts.lease->runtime_generation,
        .destination_runtime_generation = destination->runtime_generation};
  }

  MoveTabRequest request;
  request.transfer_id = transfer_id;
  request.source = move_.tab;
  request.source_lease = MoveSourceLease{
      .product_space_id = facts.binding->product_space_id,
      .principal_id = facts.lease->principal_id,
      .epoch = facts.lease->epoch,
      .runtime_generation = facts.lease->runtime_generation,
  };
  request.destination_space_id = destination->space_id;
  request.destination_runtime_generation = destination->runtime_generation;
  request.destination_epoch = destination->lease_epoch;

  move_.stage = MoveSessionView::Stage::kRunning;
  move_.destination_space_id = destination->space_id;
  move_.destination_name = destination->name;
  move_.progress = MoveTabProgress();
  move_.retrying = false;
  move_.cancelling = false;
  move_transfer_id_ = transfer_id;
  ++move_epoch_;
  // The source may report synchronously; Refresh() below then publishes the
  // state it left behind.
  move_source_->Start(request,
                      base::BindRepeating(&CommandBarService::OnMoveProgress,
                                          weak_factory_.GetWeakPtr(), show_id_,
                                          move_epoch_));
  Refresh();
  return ExecuteResult{};
}

void CommandBarService::OnMoveProgress(uint64_t show_id,
                                       uint64_t move_epoch,
                                       MoveTabProgress progress) {
  if (!showing_ || show_id != show_id_ || move_epoch != move_epoch_ ||
      move_.stage != MoveSessionView::Stage::kRunning) {
    return;
  }
  // A settled move is final: a late report cannot resurrect it.
  if (IsSettledMove(move_.progress)) {
    return;
  }
  // Without a retry or cancel in flight, a report must not move the shown
  // state backwards (a late `opening` after `ready`), unless the shown state
  // is an outcome that a retry may resume.
  const bool resumable =
      move_.retrying || move_.cancelling ||
      move_.progress.state == MoveTabState::kUncertain ||
      (move_.progress.state == MoveTabState::kFailed &&
       move_.progress.retryable);
  if (!resumable && MoveRank(progress.state) < MoveRank(move_.progress.state)) {
    return;
  }
  // Usage statistics: how a move ended, once per outcome (a late repeat of
  // the same state is not counted again). Nothing about the tab is reported.
  if (progress.state != move_.progress.state) {
    if (progress.state == MoveTabState::kReady) {
      analytics::Record(analytics::Event::kTabMovedToCloud);
    } else if (progress.state == MoveTabState::kFailed) {
      analytics::RecordError(analytics::ErrorCode::kCloudTabMoveFailed);
    }
  }
  move_.progress = progress;
  move_.retrying = false;
  move_.cancelling = false;
  if (IsSettledMove(progress)) {
    // Nothing is left to resume: the next move gets a new transfer id.
    pending_move_.reset();
  }
  Refresh();
}

CommandBarService::ExecuteResult CommandBarService::ExecuteMoveRetry() {
  if (!move_source_ || move_.stage != MoveSessionView::Stage::kRunning ||
      move_.retrying || move_.cancelling || IsSettledMove(move_.progress) ||
      !(move_.progress.retryable ||
        move_.progress.state == MoveTabState::kUncertain)) {
    return Reject(CommandBarErrorCode::kInvalidItem);
  }
  // The same transfer id: the source resumes the transfer, it never creates a
  // second one.
  move_.retrying = true;
  move_source_->Retry(move_transfer_id_);
  Refresh();
  return ExecuteResult{};
}

CommandBarService::ExecuteResult CommandBarService::ExecuteMoveCancel() {
  if (!move_source_ || move_.stage != MoveSessionView::Stage::kRunning ||
      move_.retrying || move_.cancelling ||
      !IsCancellableMoveState(move_.progress.state)) {
    return Reject(CommandBarErrorCode::kInvalidItem);
  }
  move_.cancelling = true;
  move_source_->Cancel(move_transfer_id_);
  Refresh();
  return ExecuteResult{};
}

CommandBarService::ExecuteResult CommandBarService::ExecuteMoveBack() {
  if (move_.stage == MoveSessionView::Stage::kNone ||
      (move_.stage == MoveSessionView::Stage::kRunning &&
       !IsSettledMove(move_.progress))) {
    return Reject(CommandBarErrorCode::kInvalidItem);
  }
  LeaveMove();
  return ExecuteResult{};
}

void CommandBarService::LeaveMove() {
  if (move_source_) {
    // Stops listening to the picker's listing or a settled move. It never
    // cancels a transfer.
    move_source_->Stop();
  }
  move_ = MoveSessionView();
  ++move_epoch_;
  move_transfer_id_.clear();
  last_query_text_.clear();
  Refresh();
}

}  // namespace cloud_chrome::command_bar
