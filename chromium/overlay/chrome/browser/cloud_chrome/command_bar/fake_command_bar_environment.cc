// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/fake_command_bar_environment.h"

#include <algorithm>
#include <utility>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestions.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

base::Time TestTime(int64_t seconds) {
  return base::Time::FromSecondsSinceUnixEpoch(seconds);
}

FakeCommandBarHost::FakeCommandBarHost() = default;
FakeCommandBarHost::~FakeCommandBarHost() = default;

bool FakeCommandBarHost::Show() {
  ++show_attempts;
  if (!can_show) {
    return false;
  }
  showing = true;
  ++show_count;
  return true;
}

void FakeCommandBarHost::Hide() {
  showing = false;
  ++hide_count;
}

void FakeCommandBarHost::Focus() {
  ++focus_count;
}

bool FakeCommandBarHost::IsShowing() const {
  return showing;
}

FakeCommandBarEnvironment::FakeCommandBarEnvironment(
    const FakeCommandBarHost* host)
    : host_(host) {
  facts.now = TestTime(1000);
}

FakeCommandBarEnvironment::~FakeCommandBarEnvironment() = default;

std::optional<std::string> FakeCommandBarEnvironment::GetCurrentSpaceId()
    const {
  return current_space;
}

CommandBarLeaseFacts FakeCommandBarEnvironment::GetLeaseFacts() const {
  CommandBarLeaseFacts result = facts;
  result.window_registered = current_space.has_value();
  return result;
}

CommandBarLeaseFacts FakeCommandBarEnvironment::GetLeaseFactsForSpace(
    std::string_view space_id) const {
  CommandBarLeaseFacts result;
  auto it = space_facts.find(space_id);
  if (it != space_facts.end()) {
    result = it->second;
  }
  result.now = facts.now;
  result.window_registered = HasSpace(space_id);
  return result;
}

std::vector<CommandBarEnvironment::OpenTab>
FakeCommandBarEnvironment::ListOpenTabs() const {
  return tabs;
}

bool FakeCommandBarEnvironment::HasTab(int32_t tab_id) const {
  return std::any_of(tabs.begin(), tabs.end(), [&](const OpenTab& tab) {
    return tab.tab_id == tab_id;
  });
}

bool FakeCommandBarEnvironment::ActivateTab(int32_t tab_id) {
  if (!HasTab(tab_id)) {
    return false;
  }
  activated_tabs.push_back(tab_id);
  host_showing_at_last_effect = host_ && host_->showing;
  return true;
}

std::vector<CommandBarEnvironment::SpaceInfo>
FakeCommandBarEnvironment::ListSpaces() const {
  return spaces;
}

bool FakeCommandBarEnvironment::HasSpace(std::string_view space_id) const {
  return std::any_of(spaces.begin(), spaces.end(), [&](const SpaceInfo& s) {
    return s.space_id == space_id;
  });
}

bool FakeCommandBarEnvironment::ActivateSpace(std::string_view space_id) {
  host_showing_at_last_effect = host_ && host_->showing;
  if (!activate_space_succeeds) {
    return false;
  }
  activated_spaces.emplace_back(space_id);
  return true;
}

bool FakeCommandBarEnvironment::CanCreateLocalSpace() const {
  return can_create_local_space;
}

void FakeCommandBarEnvironment::CreateLocalSpace() {
  ++created_local_spaces;
  host_showing_at_last_effect = host_ && host_->showing;
}

std::unique_ptr<CommandBarSuggestionSource>
FakeCommandBarEnvironment::CreateSuggestionSource() {
  if (!suggestions_available) {
    return nullptr;
  }
  ++sources_created;
  auto created = std::make_unique<FakeCommandBarSuggestionSource>(this);
  source = created.get();
  return created;
}

bool FakeCommandBarEnvironment::OpenUrlInNewTab(std::string_view url,
                                                uint32_t transition,
                                                bool typed_internal_page) {
  host_showing_at_last_effect = host_ && host_->showing;
  if (!open_url_succeeds || !current_space) {
    return false;
  }
  // The same sink rule as the production environment.
  if (!IsAllowedSuggestionUrl(url) &&
      !(typed_internal_page && IsAllowedTypedInternalUrl(url))) {
    return false;
  }
  opened_urls.push_back(OpenedUrl{std::string(url), transition});
  if (open_url_activates_new_tab) {
    OpenTab opened;
    opened.tab_id = 1000 + static_cast<int32_t>(opened_urls.size());
    opened.title = std::string(url);
    opened.url = std::string(url);
    opened.active = true;
    tabs.push_back(opened);
    current_tab = opened;
  }
  return true;
}

std::vector<CommandBarEnvironment::RemoteDeviceTab>
FakeCommandBarEnvironment::ListRemoteDeviceTabs() const {
  return remote_tabs;
}

bool FakeCommandBarEnvironment::CanListAllSpaces() const {
  return can_list_all_spaces && current_space.has_value();
}

std::vector<CommandBarEnvironment::OtherSpaceTab>
FakeCommandBarEnvironment::ListOtherSpaceTabs() const {
  ++list_other_space_tabs_calls;
  return other_space_tabs;
}

bool FakeCommandBarEnvironment::HasOtherSpaceTab(std::string_view space_id,
                                                 int32_t tab_id) const {
  if (current_space && *current_space == space_id) {
    return false;
  }
  return std::any_of(other_space_tabs.begin(), other_space_tabs.end(),
                     [&](const OtherSpaceTab& tab) {
                       return tab.space_id == space_id && tab.tab_id == tab_id;
                     });
}

bool FakeCommandBarEnvironment::ActivateOtherSpaceTab(
    std::string_view space_id,
    int32_t tab_id) {
  if (!HasOtherSpaceTab(space_id, tab_id) || !HasSpace(space_id) ||
      !activate_other_space_tab_succeeds) {
    return false;
  }
  // Same order as production: the Space first, then the tab in its window.
  activated_spaces.emplace_back(space_id);
  activated_other_space_tabs.push_back(
      ActivatedOtherSpaceTab{std::string(space_id), tab_id});
  host_showing_at_last_effect = host_ && host_->showing;
  return true;
}

std::unique_ptr<CloudTabSource>
FakeCommandBarEnvironment::CreateCloudTabSource() {
  if (!cloud_rows_enabled) {
    return nullptr;
  }
  ++cloud_sources_created;
  auto created = std::make_unique<FakeCloudTabSource>(this);
  cloud_source = created.get();
  created->sync_result = cloud_sync_result;
  return created;
}

bool FakeCommandBarEnvironment::CanOpenCloudViewer() const {
  return can_open_cloud_viewer;
}

bool FakeCommandBarEnvironment::OpenCloudViewer(
    const CloudViewerTarget& target) {
  host_showing_at_last_viewer_open = host_ && host_->showing;
  if (!can_open_cloud_viewer || !open_cloud_viewer_succeeds || !current_space) {
    return false;
  }
  opened_viewers.push_back(target);
  return true;
}

std::optional<CommandBarEnvironment::OpenTab>
FakeCommandBarEnvironment::GetCurrentTab() const {
  return current_tab;
}

std::unique_ptr<MoveTabSource> FakeCommandBarEnvironment::CreateMoveTabSource() {
  if (!move_rows_enabled) {
    return nullptr;
  }
  ++move_sources_created;
  auto created = std::make_unique<FakeMoveTabSource>(this);
  created->available = move_source_available;
  move_source = created.get();
  return created;
}

void FakeCommandBarEnvironment::RemoveTab(int32_t tab_id) {
  std::erase_if(tabs,
                [&](const OpenTab& tab) { return tab.tab_id == tab_id; });
}

void FakeCommandBarEnvironment::RemoveSpace(std::string_view space_id) {
  std::erase_if(spaces,
                [&](const SpaceInfo& s) { return s.space_id == space_id; });
}

void FakeCommandBarEnvironment::SetLease(
    spaces::SpaceControlLeaseRegistry::Holder holder,
    uint64_t runtime_generation,
    base::Time expires_at) {
  CommandBarLeaseFacts::Lease lease;
  lease.holder = holder;
  lease.principal_id = "principal";
  lease.epoch = 1;
  lease.runtime_generation = runtime_generation;
  lease.expires_at = expires_at;
  facts.lease = std::move(lease);
}

void FakeCommandBarEnvironment::Pair(uint64_t runtime_generation) {
  facts.binding = CommandBarLeaseFacts::Binding{
      .product_space_id = "product-1",
      .profile_ref = "/profiles/space-a",
      .native_instance_id = "native-1",
      .runtime_generation = runtime_generation,
  };
}

void FakeCommandBarEnvironment::SetSpaceLease(
    std::string_view space_id,
    spaces::SpaceControlLeaseRegistry::Holder holder,
    uint64_t runtime_generation,
    base::Time expires_at) {
  CommandBarLeaseFacts::Lease lease;
  lease.holder = holder;
  lease.principal_id = "principal";
  lease.epoch = 1;
  lease.runtime_generation = runtime_generation;
  lease.expires_at = expires_at;
  space_facts[std::string(space_id)].lease = std::move(lease);
}

void FakeCommandBarEnvironment::PairSpace(std::string_view space_id,
                                          uint64_t runtime_generation) {
  space_facts[std::string(space_id)].binding = CommandBarLeaseFacts::Binding{
      .product_space_id = "product-" + std::string(space_id),
      .profile_ref = "/profiles/" + std::string(space_id),
      .native_instance_id = "native-" + std::string(space_id),
      .runtime_generation = runtime_generation,
  };
}

FakeCloudTabSource::FakeCloudTabSource(FakeCommandBarEnvironment* env)
    : env_(env) {}

FakeCloudTabSource::~FakeCloudTabSource() {
  ++env_->cloud_sources_destroyed;
  if (env_->cloud_source == this) {
    env_->cloud_source = nullptr;
  }
}

void FakeCloudTabSource::Start(const CloudTabsRequest& request,
                               ResultCallback callback) {
  requests.push_back(request);
  callback_ = callback;
  env_->last_cloud_callback = callback;
  if (sync_result) {
    callback.Run(*sync_result);
  }
}

void FakeCloudTabSource::Stop() {
  ++stop_count;
}

void FakeCloudTabSource::Deliver(CloudTabsResult result) {
  ASSERT_FALSE(callback_.is_null());
  callback_.Run(std::move(result));
}

FakeMoveTabSource::FakeMoveTabSource(FakeCommandBarEnvironment* env)
    : env_(env) {}

FakeMoveTabSource::~FakeMoveTabSource() {
  ++env_->move_sources_destroyed;
  if (env_->move_source == this) {
    env_->move_source = nullptr;
  }
}

bool FakeMoveTabSource::IsAvailable() const {
  return available;
}

void FakeMoveTabSource::ListDestinations(const MoveDestinationsRequest& request,
                                         DestinationsCallback callback) {
  list_requests.push_back(request);
  if (sync_destinations) {
    std::move(callback).Run(*sync_destinations);
    return;
  }
  destinations_callback_ = std::move(callback);
}

void FakeMoveTabSource::Start(const MoveTabRequest& request,
                              ProgressCallback callback) {
  started.push_back(request);
  progress_callback_ = callback;
  env_->last_move_progress_callback = callback;
  if (sync_progress) {
    callback.Run(*sync_progress);
  }
}

void FakeMoveTabSource::Retry(std::string_view transfer_id) {
  retried_ids.emplace_back(transfer_id);
}

void FakeMoveTabSource::Cancel(std::string_view transfer_id) {
  cancelled_ids.emplace_back(transfer_id);
}

void FakeMoveTabSource::Stop() {
  ++stop_count;
}

void FakeMoveTabSource::DeliverDestinations(MoveDestinationsResult result) {
  ASSERT_FALSE(destinations_callback_.is_null());
  std::move(destinations_callback_).Run(std::move(result));
}

void FakeMoveTabSource::DeliverProgress(MoveTabProgress progress) {
  ASSERT_FALSE(progress_callback_.is_null());
  progress_callback_.Run(progress);
}

FakeCommandBarSuggestionSource::FakeCommandBarSuggestionSource(
    FakeCommandBarEnvironment* env)
    : env_(env) {}

FakeCommandBarSuggestionSource::~FakeCommandBarSuggestionSource() {
  ++env_->sources_destroyed;
  if (env_->source == this) {
    env_->source = nullptr;
  }
}

void FakeCommandBarSuggestionSource::Start(std::string_view text,
                                           ResultsCallback callback) {
  started_texts.emplace_back(text);
  env_->last_suggestion_callback = callback;
  callbacks_.emplace_back(std::string(text), callback);
  if (!sync_results.empty()) {
    callback.Run(sync_results);
  }
}

void FakeCommandBarSuggestionSource::Stop() {
  ++stop_count;
}

void FakeCommandBarSuggestionSource::Deliver(
    std::vector<CommandBarSuggestion> results) {
  ASSERT_FALSE(callbacks_.empty());
  callbacks_.back().second.Run(std::move(results));
}

void FakeCommandBarSuggestionSource::DeliverFor(
    std::string_view text,
    std::vector<CommandBarSuggestion> results) {
  for (auto& [started, callback] : callbacks_) {
    if (started == text) {
      callback.Run(std::move(results));
      return;
    }
  }
  FAIL() << "no Start() for " << text;
}

CommandBarSuggestion MakeSuggestion(std::string destination_url,
                                    std::string contents,
                                    std::string description,
                                    bool is_search) {
  CommandBarSuggestion suggestion;
  suggestion.destination_url = std::move(destination_url);
  suggestion.contents = std::move(contents);
  suggestion.description = std::move(description);
  suggestion.is_search = is_search;
  suggestion.transition = 1;  // ui::PAGE_TRANSITION_TYPED
  return suggestion;
}

RecordingObserver::RecordingObserver() = default;
RecordingObserver::~RecordingObserver() = default;

void RecordingObserver::OnItemsChanged(const CommandBarSnapshot& snapshot) {
  snapshots.push_back(snapshot);
}

void RecordingObserver::OnReset() {
  ++reset_count;
}

std::string FakeCommandBarEnvironment::RouteKey(std::string_view id) const {
  return id == "space-b" ? route_key : std::string();
}

bool FakeCommandBarEnvironment::OpenRoute(std::string_view id,
                                          std::string_view key,
                                          std::string_view url) {
  routed_url = std::string(url);
  return key == RouteKey(id);
}

}  // namespace cloud_chrome::command_bar
