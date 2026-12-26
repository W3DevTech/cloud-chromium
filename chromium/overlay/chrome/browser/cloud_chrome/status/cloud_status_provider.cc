// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/status/cloud_status_provider.h"

#include <optional>
#include <string>
#include <utility>

#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_targets.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"
#include "chrome/browser/cloud_chrome/machines/paired_credentials.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/embedder_browser_window_features.h"

namespace cloud_chrome::status {

namespace {

CloudLeaseHolder ToModelHolder(
    spaces::SpaceControlLeaseRegistry::Holder holder) {
  switch (holder) {
    case spaces::SpaceControlLeaseRegistry::Holder::kHuman:
      return CloudLeaseHolder::kHuman;
    case spaces::SpaceControlLeaseRegistry::Holder::kAgent:
      return CloudLeaseHolder::kAgent;
    case spaces::SpaceControlLeaseRegistry::Holder::kUnowned:
      return CloudLeaseHolder::kNone;
  }
  return CloudLeaseHolder::kNone;
}

std::optional<CloudStatusInputs::ActiveSpace> ComputeActiveSpace(
    BrowserWindowInterface* window,
    spaces::SpaceBrowserService* service) {
  if (!window || !service || !IsSpaceLayoutEnabled(window->GetProfile())) {
    return std::nullopt;
  }
  CloudStatusInputs::ActiveSpace space;
  space.label = base::UTF16ToUTF8(service->window_switcher()->GetName(window));

  // SP-05: the row reports the Space this window owns, whatever Space of the
  // profile that is; two Space windows of one profile report their own ids.
  const std::optional<std::string> space_id =
      service->GetSpaceForWindow(window);
  if (!space_id) {
    // A Space window whose Space is not registered (for example the shell
    // profile). The mapping reports this as unknown and explains why.
    return space;
  }
  space.registered = true;

  const std::optional<spaces::SpaceBrowserService::NativeSpaceBinding> binding =
      service->GetNativeSpaceBinding(*space_id);
  if (binding) {
    space.runtime_generation = binding->runtime_generation;
  }

  const std::optional<spaces::SpaceControlLeaseRegistry::Lease> lease =
      service->control_leases()->GetLease(*space_id);
  if (lease) {
    space.lease_holder = ToModelHolder(lease->holder);
    space.lease_epoch = lease->epoch;
    space.lease_active = lease->expires_at > base::Time::Now();
    space.lease_expired = !space.lease_active;
  }
  return space;
}

std::optional<CloudStatusInputs::CommandBar> ComputeCommandBar(
    BrowserWindowInterface* window) {
  if (!window) {
    return std::nullopt;
  }
  EmbedderBrowserWindowFeatures* features =
      EmbedderBrowserWindowFeatures::From(window);
  CloudStatusInputs::CommandBar command_bar;
  command_bar.available =
      features && features->command_bar_service() != nullptr;
  return command_bar;
}

std::optional<CloudStatusInputs::CloudSandbox> ComputeCloudSandbox() {
  launcher::CloudLauncherClient* client = launcher::CloudLauncherClient::Get();
  if (!client) {
    return std::nullopt;
  }
  using State = CloudStatusInputs::CloudSandbox::State;
  CloudStatusInputs::CloudSandbox sandbox;
  sandbox.system_id = client->install_id();
  if (const auto& last = client->last_status()) {
    switch (last->kind) {
      case launcher::SandboxStatus::Kind::kRunning:
        sandbox.state = State::kRunning;
        sandbox.worker_origin = last->worker_origin.spec();
        break;
      case launcher::SandboxStatus::Kind::kWaitlist:
        sandbox.state = State::kWaitlist;
        sandbox.message = last->message;
        break;
      case launcher::SandboxStatus::Kind::kError:
        sandbox.state = State::kError;
        sandbox.message = last->message;
        break;
    }
  }
  return sandbox;
}

std::optional<CloudStatusInputs::Account> ComputeAccount() {
  account::CloudAccountService* service = account::CloudAccountService::Get();
  if (!service) {
    return std::nullopt;
  }
  CloudStatusInputs::Account account;
  account.signed_in = service->signed_in();
  if (account.signed_in) {
    account.display_name = service->display_name();
    account.linked = service->linked();
    account.link_error = service->link_error();
    account.linking = service->link_in_flight();
  }
  return account;
}

std::vector<CloudStatusInputs::OwnComputer> ComputeComputers(
    Profile* profile) {
  std::vector<CloudStatusInputs::OwnComputer> computers;
  machines::MachineRegistry* registry = machines::MachineRegistry::Get();
  if (!registry || !profile || !cloud_tabs::MayUseOwnMachines(profile)) {
    return computers;
  }
  using State = machines::PairedCredentials::Health::State;
  for (const machines::Machine& machine : registry->List()) {
    machines::PairedCredentials* credentials =
        registry->CredentialsFor(machine.id);
    if (!credentials) {
      continue;
    }
    const machines::PairedCredentials::Health health = credentials->health();
    CloudStatusInputs::OwnComputer computer;
    computer.name = machine.name;
    computer.address = machine.host;
    computer.label = machines::PairedCredentials::Label(health.state);
    if (health.state == State::kConnected) {
      computer.state = CloudStatusState::kPass;
      computer.reason = "Tabs moved there run on that computer.";
    } else {
      computer.state = CloudStatusState::kFail;
      computer.reason = health.detail;
    }
    computers.push_back(std::move(computer));
  }
  return computers;
}

}  // namespace

CloudStatusInputs ComputeCloudStatusInputs(BrowserWindowInterface* window) {
  CloudStatusInputs inputs;
  Profile* profile = window ? window->GetProfile() : nullptr;
  inputs.cloud_browsing_enabled = IsCloudBrowsingEnabled(profile);

  spaces::SpaceBrowserService* service =
      (g_browser_process && g_browser_process->GetFeatures())
          ? g_browser_process->GetFeatures()->space_browser_service()
          : nullptr;
  inputs.active_space = ComputeActiveSpace(window, service);
  inputs.command_bar = ComputeCommandBar(window);
  if (inputs.cloud_browsing_enabled) {
    inputs.cloud_sandbox = ComputeCloudSandbox();
  }
  inputs.account = ComputeAccount();
  inputs.computers = ComputeComputers(profile);

  // relaunch_pending, signed_in, control_plane and last_error have no native
  // datum in this build. Leaving them empty is deliberate: the mapping shows
  // "unknown" with the reason instead of inventing state.
  return inputs;
}

std::vector<CloudStatusCheck> BuildCloudStatusChecks(
    BrowserWindowInterface* window) {
  return ComputeCloudStatusChecks(ComputeCloudStatusInputs(window));
}

}  // namespace cloud_chrome::status
