// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_chrome_status/cloud_chrome_status_page_handler.h"

#include <utility>
#include <vector>

#include "chrome/browser/cloud_chrome/status/cloud_status_model.h"
#include "chrome/browser/cloud_chrome/status/cloud_status_provider.h"

namespace cloud_chrome::status {

namespace {

mojom::CheckState ToMojoState(CloudStatusState state) {
  switch (state) {
    case CloudStatusState::kPass:
      return mojom::CheckState::kPass;
    case CloudStatusState::kFail:
      return mojom::CheckState::kFail;
    case CloudStatusState::kUnknown:
      return mojom::CheckState::kUnknown;
  }
  return mojom::CheckState::kUnknown;
}

mojom::StatusSnapshotPtr ToMojoSnapshot(
    std::vector<CloudStatusCheck> checks) {
  auto snapshot = mojom::StatusSnapshot::New();
  snapshot->checks.reserve(checks.size());
  for (CloudStatusCheck& check : checks) {
    snapshot->checks.push_back(mojom::StatusCheck::New(
        check.label, ToMojoState(check.state), check.detail, check.reason));
  }
  return snapshot;
}

}  // namespace

CloudChromeStatusPageHandler::CloudChromeStatusPageHandler(
    mojo::PendingReceiver<cloud_chrome::status::mojom::PageHandler> receiver,
    BrowserWindowInterface* window)
    : window_(window), receiver_(this, std::move(receiver)) {}

CloudChromeStatusPageHandler::~CloudChromeStatusPageHandler() = default;

void CloudChromeStatusPageHandler::GetStatus(GetStatusCallback callback) {
  std::move(callback).Run(
      ToMojoSnapshot(BuildCloudStatusChecks(window_.get())));
}

}  // namespace cloud_chrome::status
