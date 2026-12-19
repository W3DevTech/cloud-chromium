// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_cloud_tabs.h"

#include <utility>

namespace cloud_chrome::command_bar {

DisabledCloudTabSource::DisabledCloudTabSource() = default;
DisabledCloudTabSource::~DisabledCloudTabSource() = default;

void DisabledCloudTabSource::Start(const CloudTabsRequest& request,
                                   ResultCallback callback) {
  CloudTabsResult result;
  result.status = CloudTabsStatus::kProviderDisabled;
  callback.Run(std::move(result));
}

void DisabledCloudTabSource::Stop() {}

}  // namespace cloud_chrome::command_bar
