// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_chrome_command_bar/command_bar_page_handler.h"

#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"

namespace cloud_chrome::command_bar {

namespace {

mojom::ItemKind ToMojo(CommandBarItemKind kind) {
  switch (kind) {
    case CommandBarItemKind::kOpenTab:
      return mojom::ItemKind::kOpenTab;
    case CommandBarItemKind::kSpaceSwitch:
      return mojom::ItemKind::kSpaceSwitch;
    case CommandBarItemKind::kSpaceNewLocal:
      return mojom::ItemKind::kSpaceNewLocal;
    case CommandBarItemKind::kSpaceTakeover:
      return mojom::ItemKind::kSpaceTakeover;
    case CommandBarItemKind::kSpaceHandback:
      return mojom::ItemKind::kSpaceHandback;
    case CommandBarItemKind::kSignIn:
      return mojom::ItemKind::kSignIn;
    case CommandBarItemKind::kStatus:
      return mojom::ItemKind::kStatus;
    case CommandBarItemKind::kSuggestionUrl:
      return mojom::ItemKind::kSuggestionUrl;
    case CommandBarItemKind::kSuggestionSearch:
      return mojom::ItemKind::kSuggestionSearch;
    case CommandBarItemKind::kCloudTab:
      return mojom::ItemKind::kCloudTab;
    case CommandBarItemKind::kOtherSpaceTab:
      return mojom::ItemKind::kOtherSpaceTab;
    case CommandBarItemKind::kSpaceMoveTab:
      return mojom::ItemKind::kSpaceMoveTab;
    case CommandBarItemKind::kMoveDestination:
      return mojom::ItemKind::kMoveDestination;
    case CommandBarItemKind::kMoveRetry:
      return mojom::ItemKind::kMoveRetry;
    case CommandBarItemKind::kMoveCancel:
      return mojom::ItemKind::kMoveCancel;
    case CommandBarItemKind::kMoveBack:
      return mojom::ItemKind::kMoveBack;
    case CommandBarItemKind::kRemoteTab:
      return mojom::ItemKind::kRemoteTab;
    case CommandBarItemKind::kRemoteTabMove:
      return mojom::ItemKind::kRemoteTabMove;
  }
  return mojom::ItemKind::kStatus;
}

mojom::Mode ToMojo(CommandBarMode mode) {
  return mode == CommandBarMode::kMoveToCloud ? mojom::Mode::kMoveToCloud
                                              : mojom::Mode::kList;
}

mojom::Location ToMojo(CommandBarLocation location) {
  return location == CommandBarLocation::kCloud ? mojom::Location::kCloud
                                                : mojom::Location::kLocal;
}

mojom::ErrorCode ToMojo(CommandBarErrorCode code) {
  switch (code) {
    case CommandBarErrorCode::kOk:
      return mojom::ErrorCode::kOk;
    case CommandBarErrorCode::kInvalidItem:
      return mojom::ErrorCode::kInvalidItem;
    case CommandBarErrorCode::kRowDisabled:
      return mojom::ErrorCode::kRowDisabled;
    case CommandBarErrorCode::kWindowGone:
      return mojom::ErrorCode::kWindowGone;
    case CommandBarErrorCode::kTargetGone:
      return mojom::ErrorCode::kTargetGone;
    case CommandBarErrorCode::kScopeUnavailable:
      return mojom::ErrorCode::kScopeUnavailable;
    case CommandBarErrorCode::kBlockedUrl:
      return mojom::ErrorCode::kBlockedUrl;
  }
  return mojom::ErrorCode::kInvalidItem;
}

mojom::ItemPtr ToMojo(const CommandBarItem& item) {
  auto result = mojom::Item::New();
  result->id = item.id;
  result->kind = ToMojo(item.kind);
  result->title = item.title;
  result->subtitle = item.subtitle;
  result->location = ToMojo(item.location);
  result->enabled = item.enabled;
  result->disabled_reason = std::string(DisabledReasonCode(item.disabled_reason));
  result->disabled_explanation = item.disabled_explanation;
  result->url = item.url;
  // The Space's display name only (All Spaces rows). item.space_id is
  // deliberately not copied: the page never sees a Space id.
  result->space_label = item.space_label;
  result->pinned = item.pinned;
  result->same_profile = item.same_profile;
  result->reusable = item.reusable;
  result->route_key = item.route_key;
  // Presentation of a move's state; the page never sends it back.
  result->move_state = item.move_state;
  return result;
}

}  // namespace

CommandBarPageHandler::CommandBarPageHandler(
    mojo::PendingReceiver<mojom::PageHandler> receiver,
    mojo::PendingRemote<mojom::Page> page,
    base::WeakPtr<CommandBarService> service,
    base::RepeatingClosure show_ui)
    : receiver_(this, std::move(receiver)),
      page_(std::move(page)),
      service_(std::move(service)),
      show_ui_(std::move(show_ui)) {
  if (!service_) {
    return;
  }
  service_->AddObserver(this);
  // The page loads after the service started the show; tell it which one.
  if (service_->IsShowing()) {
    page_->ShowStarted(service_->show_id());
  }
}

CommandBarPageHandler::~CommandBarPageHandler() {
  if (service_) {
    service_->RemoveObserver(this);
  }
}

void CommandBarPageHandler::ShowUI() {
  // Only a bar the service still considers open is presented: a late call
  // from a page whose show already ended must not reveal a stale bubble.
  if (service_ && service_->IsShowing() && show_ui_) {
    show_ui_.Run();
  }
}

void CommandBarPageHandler::Query(uint64_t show_id,
                                  uint64_t query_id,
                                  const std::string& text) {
  if (service_) {
    // The service drops the call unless both ids are current.
    service_->Query(show_id, query_id, text);
  }
}

void CommandBarPageHandler::SetScope(uint64_t show_id,
                                     mojom::Scope scope,
                                     SetScopeCallback callback) {
  if (!service_) {
    std::move(callback).Run(mojom::ErrorCode::kScopeUnavailable);
    return;
  }
  const CommandBarScope requested = scope == mojom::Scope::kAllSpaces
                                        ? CommandBarScope::kAllSpaces
                                        : CommandBarScope::kCurrentSpace;
  std::move(callback).Run(ToMojo(service_->SetScope(show_id, requested)));
}

void CommandBarPageHandler::Execute(uint64_t show_id,
                                    const std::string& item_id,
                                    ExecuteCallback callback) {
  auto result = mojom::ExecuteResult::New();
  if (!service_) {
    result->error = mojom::ErrorCode::kInvalidItem;
    std::move(callback).Run(std::move(result));
    return;
  }
  // Running the effect may close the bar and this page's host. The reply is
  // built from the returned value only, and host close is deferred, so the
  // callback below is still valid.
  const CommandBarService::ExecuteResult outcome =
      service_->Execute(show_id, item_id);
  result->error = ToMojo(outcome.error);
  result->disabled_reason =
      std::string(DisabledReasonCode(outcome.disabled_reason));
  std::move(callback).Run(std::move(result));
}

void CommandBarPageHandler::Close() {
  if (service_) {
    service_->Hide();
  }
}

void CommandBarPageHandler::OnItemsChanged(const CommandBarSnapshot& snapshot) {
  std::vector<mojom::ItemPtr> items;
  items.reserve(snapshot.items.size());
  for (const CommandBarItem& item : snapshot.items) {
    items.push_back(ToMojo(item));
  }
  page_->ItemsChanged(snapshot.show_id, snapshot.query_id, std::move(items),
                      ToMojo(snapshot.mode));
}

void CommandBarPageHandler::OnReset() {
  page_->Reset();
}

}  // namespace cloud_chrome::command_bar
