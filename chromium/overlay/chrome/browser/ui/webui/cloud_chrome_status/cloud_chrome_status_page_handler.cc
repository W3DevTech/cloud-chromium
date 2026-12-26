// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_chrome_status/cloud_chrome_status_page_handler.h"

#include <utility>
#include <vector>

#include "base/barrier_closure.h"
#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_targets.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"  // nogncheck
#include "chrome/browser/cloud_chrome/machines/paired_credentials.h"  // nogncheck
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"  // nogncheck
#include "chrome/browser/cloud_chrome/status/cloud_status_model.h"
#include "chrome/browser/cloud_chrome/status/cloud_status_provider.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"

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
    BrowserWindowInterface* window,
    content::WebContents* contents)
    : window_(window),
      contents_(contents),
      receiver_(this, std::move(receiver)) {}

CloudChromeStatusPageHandler::~CloudChromeStatusPageHandler() = default;

void CloudChromeStatusPageHandler::GetStatus(GetStatusCallback callback) {
  std::vector<machines::PairedCredentials*> computers;
  machines::MachineRegistry* registry = machines::MachineRegistry::Get();
  if (registry && window_ && !Held() &&
      cloud_tabs::MayUseOwnMachines(window_->GetProfile())) {
    for (const machines::Machine& machine : registry->List()) {
      if (machines::PairedCredentials* credentials =
              registry->CredentialsFor(machine.id)) {
        computers.push_back(credentials);
      }
    }
  }
  if (computers.empty()) {
    Reply(std::move(callback));
    return;
  }
  const base::RepeatingClosure checked = base::BarrierClosure(
      computers.size(),
      base::BindOnce(&CloudChromeStatusPageHandler::Reply,
                     weak_factory_.GetWeakPtr(), std::move(callback)));
  for (machines::PairedCredentials* credentials : computers) {
    credentials->Check(checked);
  }
}

void CloudChromeStatusPageHandler::Reply(GetStatusCallback callback) {
  CloudStatusInputs inputs = ComputeCloudStatusInputs(window_.get());
  if (Held()) {
    inputs.computers.clear();
  }
  std::move(callback).Run(ToMojoSnapshot(ComputeCloudStatusChecks(inputs)));
}

bool CloudChromeStatusPageHandler::Held() {
  return spaces::SpaceBrowserService::IsAgentHeldContents(contents_);
}

}  // namespace cloud_chrome::status
