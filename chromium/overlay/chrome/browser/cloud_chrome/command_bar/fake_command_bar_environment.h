// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_FAKE_COMMAND_BAR_ENVIRONMENT_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_FAKE_COMMAND_BAR_ENVIRONMENT_H_

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_environment.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_host_interface.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "url/url_util.h"

namespace cloud_chrome::command_bar {

// Test-only fakes for the command bar's seams, shared by the policy, provider
// and service tests.

base::Time TestTime(int64_t seconds);

// The production browser registers chrome:// as a standard scheme with a host
// (content::RegisterContentSchemes); a plain unit test process does not. This
// does the same for the lifetime of the object, so chrome:// URLs parse here as
// they do in the browser.
class ScopedChromeUiScheme {
 public:
  ScopedChromeUiScheme() { url::AddStandardScheme("chrome", url::SCHEME_WITH_HOST); }

 private:
  url::ScopedSchemeRegistryForTests registry_;
};

class FakeCommandBarHost : public CommandBarHostInterface {
 public:
  FakeCommandBarHost();
  ~FakeCommandBarHost() override;

  // CommandBarHostInterface:
  bool Show() override;
  void Hide() override;
  void Focus() override;
  bool IsShowing() const override;

  // When false, Show() presents nothing and reports it, like a host whose
  // window is gone or whose previous bubble is still closing.
  bool can_show = true;
  bool showing = false;
  int show_count = 0;
  // Every Show() call, including ones that presented nothing.
  int show_attempts = 0;
  int hide_count = 0;
  int focus_count = 0;
};

class FakeCommandBarEnvironment;

// A cloud tab source the test drives by hand. It is test data only: nothing in
// production builds fake cloud tabs.
class FakeCloudTabSource : public CloudTabSource {
 public:
  explicit FakeCloudTabSource(FakeCommandBarEnvironment* env);
  ~FakeCloudTabSource() override;

  // CloudTabSource:
  void Start(const CloudTabsRequest& request, ResultCallback callback) override;
  void Stop() override;

  // Delivers `result` through the callback of the latest Start(), even after
  // Stop(), so tests can prove the service drops late results.
  void Deliver(CloudTabsResult result);

  std::vector<CloudTabsRequest> requests;
  int stop_count = 0;
  // Delivered synchronously from inside Start() when set.
  std::optional<CloudTabsResult> sync_result;

 private:
  raw_ptr<FakeCommandBarEnvironment> env_;
  ResultCallback callback_;
};

// A Move source the test drives by hand. It is test data only: production
// builds no fake destinations and starts no fake move.
class FakeMoveTabSource : public MoveTabSource {
 public:
  explicit FakeMoveTabSource(FakeCommandBarEnvironment* env);
  ~FakeMoveTabSource() override;

  // MoveTabSource:
  bool IsAvailable() const override;
  void ListDestinations(const MoveDestinationsRequest& request,
                        DestinationsCallback callback) override;
  void Start(const MoveTabRequest& request, ProgressCallback callback) override;
  void Retry(std::string_view transfer_id) override;
  void Cancel(std::string_view transfer_id) override;
  void Stop() override;

  // Delivers through the callback of the latest ListDestinations(), even after
  // Stop(), so tests can prove the service drops late results.
  void DeliverDestinations(MoveDestinationsResult result);
  // Delivers through the callback of the latest Start(), even after Stop().
  void DeliverProgress(MoveTabProgress progress);

  bool available = true;
  std::vector<MoveDestinationsRequest> list_requests;
  std::vector<MoveTabRequest> started;
  std::vector<std::string> retried_ids;
  std::vector<std::string> cancelled_ids;
  int stop_count = 0;
  // Delivered synchronously from inside ListDestinations() when set.
  std::optional<MoveDestinationsResult> sync_destinations;
  // Delivered synchronously from inside Start() when set.
  std::optional<MoveTabProgress> sync_progress;

 private:
  raw_ptr<FakeCommandBarEnvironment> env_;
  DestinationsCallback destinations_callback_;
  ProgressCallback progress_callback_;
};

// A suggestion source the test drives by hand.
class FakeCommandBarSuggestionSource : public CommandBarSuggestionSource {
 public:
  explicit FakeCommandBarSuggestionSource(FakeCommandBarEnvironment* env);
  ~FakeCommandBarSuggestionSource() override;

  // CommandBarSuggestionSource:
  void Start(std::string_view text, ResultsCallback callback) override;
  void Stop() override;

  // Delivers `results` through the callback of the latest Start().
  void Deliver(std::vector<CommandBarSuggestion> results);
  // Delivers through the callback of the Start() that received `text`, which
  // may be an earlier, superseded query.
  void DeliverFor(std::string_view text,
                  std::vector<CommandBarSuggestion> results);

  std::vector<std::string> started_texts;
  int stop_count = 0;
  // Results delivered synchronously from inside Start(), like the real
  // autocomplete controller does.
  std::vector<CommandBarSuggestion> sync_results;

 private:
  raw_ptr<FakeCommandBarEnvironment> env_;
  std::vector<std::pair<std::string, ResultsCallback>> callbacks_;
};

CommandBarSuggestion MakeSuggestion(std::string destination_url,
                                    std::string contents,
                                    std::string description = "",
                                    bool is_search = false);

class FakeCommandBarEnvironment : public CommandBarEnvironment {
 public:
  // `host`, when given, lets effects record whether the bar was still showing
  // when they ran.
  explicit FakeCommandBarEnvironment(const FakeCommandBarHost* host = nullptr);
  ~FakeCommandBarEnvironment() override;

  // CommandBarEnvironment:
  std::optional<std::string> GetCurrentSpaceId() const override;
  CommandBarLeaseFacts GetLeaseFacts() const override;
  CommandBarLeaseFacts GetLeaseFactsForSpace(
      std::string_view space_id) const override;
  std::vector<OpenTab> ListOpenTabs() const override;
  bool HasTab(int32_t tab_id) const override;
  bool ActivateTab(int32_t tab_id) override;
  std::vector<SpaceInfo> ListSpaces() const override;
  bool HasSpace(std::string_view space_id) const override;
  bool ActivateSpace(std::string_view space_id) override;
  bool CanCreateLocalSpace() const override;
  void CreateLocalSpace() override;
  std::unique_ptr<CommandBarSuggestionSource> CreateSuggestionSource() override;
  std::vector<RemoteDeviceTab> ListRemoteDeviceTabs() const override;
  bool OpenUrlInNewTab(std::string_view url,
                       uint32_t transition,
                       bool typed_internal_page) override;
  bool CanListAllSpaces() const override;
  std::vector<OtherSpaceTab> ListOtherSpaceTabs() const override;
  bool HasOtherSpaceTab(std::string_view space_id,
                        int32_t tab_id) const override;
  bool ActivateOtherSpaceTab(std::string_view space_id,
                             int32_t tab_id) override;
  std::unique_ptr<CloudTabSource> CreateCloudTabSource() override;
  bool CanOpenCloudViewer() const override;
  bool OpenCloudViewer(const CloudViewerTarget& target) override;
  std::optional<OpenTab> GetCurrentTab() const override;
  std::unique_ptr<MoveTabSource> CreateMoveTabSource() override;

  // Test controls.
  void RemoveTab(int32_t tab_id);
  void RemoveSpace(std::string_view space_id);
  void SetLease(spaces::SpaceControlLeaseRegistry::Holder holder,
                uint64_t runtime_generation,
                base::Time expires_at);
  void Pair(uint64_t runtime_generation);
  // Lease and binding of ANOTHER Space (default: an unpaired Space with no
  // lease). The current Space's own state stays in `facts`.
  void SetSpaceLease(std::string_view space_id,
                     spaces::SpaceControlLeaseRegistry::Holder holder,
                     uint64_t runtime_generation,
                     base::Time expires_at);
  void PairSpace(std::string_view space_id, uint64_t runtime_generation);

  // State.
  std::optional<std::string> current_space = "space-a";
  CommandBarLeaseFacts facts;
  std::vector<OpenTab> tabs;
  std::string RouteKey(std::string_view id) const override;
  bool OpenRoute(std::string_view id, std::string_view key,
                 std::string_view url) override;
  std::string route_key;
  std::string routed_url;
  std::vector<SpaceInfo> spaces;
  bool can_create_local_space = true;
  bool suggestions_available = true;
  bool open_url_succeeds = true;
  // Other devices' tabs (the synced snapshot).
  std::vector<RemoteDeviceTab> remote_tabs;
  // When set, a successful OpenUrlInNewTab adds a tab with that address, makes
  // it the active one (`tabs` and `current_tab`), like a new foreground tab.
  bool open_url_activates_new_tab = false;

  // All Spaces. `other_space_tabs` are the tabs of Spaces other than
  // `current_space`; the fake has no operation that moves or inserts a tab
  // between Spaces, so a test can assert the lists are unchanged by an effect.
  bool can_list_all_spaces = true;
  std::vector<OtherSpaceTab> other_space_tabs;
  mutable int list_other_space_tabs_calls = 0;
  // Binding/lease facts of other Spaces, keyed by Space id.
  std::map<std::string, CommandBarLeaseFacts, std::less<>> space_facts;
  struct ActivatedOtherSpaceTab {
    std::string space_id;
    int32_t tab_id = 0;
  };
  std::vector<ActivatedOtherSpaceTab> activated_other_space_tabs;
  bool activate_other_space_tab_succeeds = true;

  // Recorded effects.
  std::vector<int32_t> activated_tabs;
  std::vector<std::string> activated_spaces;
  // False models a Space service that is gone or a Space that was removed
  // between the render and the click.
  bool activate_space_succeeds = true;
  int created_local_spaces = 0;
  bool host_showing_at_last_effect = false;
  struct OpenedUrl {
    std::string url;
    uint32_t transition = 0;
  };
  std::vector<OpenedUrl> opened_urls;

  // Cloud rows. `cloud_rows_enabled` stands in for the second feature flag.
  bool cloud_rows_enabled = false;
  bool can_open_cloud_viewer = true;
  bool open_cloud_viewer_succeeds = true;
  // Handed to every new cloud source, which delivers it synchronously from
  // Start().
  std::optional<CloudTabsResult> cloud_sync_result;
  std::vector<CloudViewerTarget> opened_viewers;
  bool host_showing_at_last_viewer_open = false;
  // The live cloud source of the current show, or null.
  raw_ptr<FakeCloudTabSource> cloud_source = nullptr;
  int cloud_sources_created = 0;
  int cloud_sources_destroyed = 0;
  // The result callback of the most recent cloud Start(), kept after its source
  // is destroyed so tests can replay a late result of a finished show.
  CloudTabSource::ResultCallback last_cloud_callback;

  // Move. `move_rows_enabled` stands in for the cloud rows flag as it gates
  // the Move source; `current_tab` is the window's active tab.
  bool move_rows_enabled = false;
  bool move_source_available = true;
  std::optional<OpenTab> current_tab;
  raw_ptr<FakeMoveTabSource> move_source = nullptr;
  int move_sources_created = 0;
  int move_sources_destroyed = 0;
  // The callbacks of the most recent source, kept after it is destroyed so
  // tests can replay a late result of a finished show.
  MoveTabSource::ProgressCallback last_move_progress_callback;

  // The live suggestion source of the current show, or null.
  raw_ptr<FakeCommandBarSuggestionSource> source = nullptr;
  // The callback of the most recent Start(), kept after the source is destroyed
  // so a test can replay a late result of a closed or earlier show.
  CommandBarSuggestionSource::ResultsCallback last_suggestion_callback;
  int sources_created = 0;
  int sources_destroyed = 0;

 private:
  raw_ptr<const FakeCommandBarHost> host_;
};

class RecordingObserver : public CommandBarService::Observer {
 public:
  RecordingObserver();
  ~RecordingObserver() override;

  // CommandBarService::Observer:
  void OnItemsChanged(const CommandBarSnapshot& snapshot) override;
  void OnReset() override;

  std::vector<CommandBarSnapshot> snapshots;
  int reset_count = 0;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_FAKE_COMMAND_BAR_ENVIRONMENT_H_
