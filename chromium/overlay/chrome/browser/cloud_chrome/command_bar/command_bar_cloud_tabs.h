// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_CLOUD_TABS_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_CLOUD_TABS_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"

namespace cloud_chrome::command_bar {

// Plain data for read-only cloud tab rows. It mirrors the outer contracts
// (packages/contracts/src/types.ts `PageSummary`, `SpaceLifecycleState`;
// stream.ts `ViewerState`) and adds nothing to them: the rows reuse
// pages.list as it is. The pure model never links networking or the product
// session; a CloudTabSource supplies this data.

// Server-side lifecycle of the cloud Space's runtime (contracts
// `SpaceLifecycleState`).
enum class CloudRuntimeState {
  kActive,
  kStopped,
  kFailed,
};

// State of the viewer for one tab (contracts `ViewerState`). kNone means no
// viewer is known for the tab. Independent of CloudRuntimeState: a runtime can
// be up while its viewer is reconnecting or its grant has expired.
enum class CloudViewerState {
  kNone,
  kConnecting,
  kStreaming,
  kReconnecting,
  kExpired,
  kClosed,
};

// One tab as pages.list returned it (contracts `PageSummary`). It has no
// favicon and no Space name.
struct CloudTab {
  std::string space_id;
  std::string page_id;
  uint64_t runtime_generation = 0;
  uint64_t document_generation = 0;
  std::string url;
  std::string title;
  bool active = false;
  // PageSummary.lifecycleState == "open". Closed pages are never shown.
  bool open = true;
  CloudViewerState viewer_state = CloudViewerState::kNone;
};

// The tabs of one cloud Space, together with the generation the request was
// made for.
struct CloudSpaceListing {
  std::string space_id;
  std::string space_name;
  // The runtime generation the request carried (from the authoritative Space
  // and lease information at request time). The bar rejects the listing when
  // this no longer matches the window's binding, and any tab whose own
  // generation differs.
  uint64_t requested_runtime_generation = 0;
  CloudRuntimeState runtime_state = CloudRuntimeState::kActive;
  std::vector<CloudTab> tabs;
};

// Why a listing could not be produced, or kOk. The non-ok values mirror the
// stable server and session errors the bar forwards.
enum class CloudTabsStatus {
  kOk,
  // No source is wired in this build (the browser has no product session).
  kProviderDisabled,
  // Transport failure or any error the bar cannot classify.
  kUnavailable,
  kNotSignedIn,
  kSessionExpired,
  // pages.list refused: an agent holds the lease (NOT_AUTHORIZED).
  kAgentHoldsLease,
  // The server answered RUNTIME_REPLACED.
  kRuntimeReplaced,
};

struct CloudTabsResult {
  CloudTabsStatus status = CloudTabsStatus::kProviderDisabled;
  std::vector<CloudSpaceListing> spaces;
};

// What the bar asks of a source for one show. The source must not widen it.
struct CloudTabsRequest {
  // The window's own product Space and its native binding's runtime
  // generation; empty and 0 for a Space that is not paired.
  std::string current_product_space_id;
  uint64_t current_runtime_generation = 0;
  // Always kCurrentSpace today: scope resets on every show and cannot be
  // changed in this build. A source must not read other Spaces' tabs for
  // kCurrentSpace.
  CommandBarScope scope = CommandBarScope::kCurrentSpace;
};

// Reads cloud tabs for one show of the bar. One source serves one show; the
// service creates it on show and destroys it on hide, so no request or cache
// outlives the bar.
class CloudTabSource {
 public:
  using ResultCallback = base::RepeatingCallback<void(CloudTabsResult)>;

  virtual ~CloudTabSource() = default;

  // May run the callback zero or more times, including synchronously from
  // inside Start(). Each call carries the complete current result. Never runs
  // after Stop() or destruction.
  virtual void Start(const CloudTabsRequest& request,
                     ResultCallback callback) = 0;
  virtual void Stop() = 0;
};

// The production source while no browser-side product session exists: it
// reports kProviderDisabled and reads nothing. It exists so the bar says why
// there are no cloud rows instead of faking data or holding credentials.
class DisabledCloudTabSource : public CloudTabSource {
 public:
  DisabledCloudTabSource();
  ~DisabledCloudTabSource() override;

  void Start(const CloudTabsRequest& request, ResultCallback callback) override;
  void Stop() override;
};

// What activating a cloud row opens. Captured at render time and fenced
// against the newest listing at execute time. The bar never forwards input:
// the cloud viewer owns the surface/viewport handshake, and the page it shows
// accepts no input until the worker's surface_ready event is validated and a
// frame matching the current page state has been presented.
struct CloudViewerTarget {
  std::string space_id;
  std::string page_id;
  uint64_t runtime_generation = 0;
  uint64_t document_generation = 0;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_CLOUD_TABS_H_
