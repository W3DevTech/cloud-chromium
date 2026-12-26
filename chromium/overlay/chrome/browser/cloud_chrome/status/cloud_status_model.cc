// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/status/cloud_status_model.h"

#include <string_view>

#include "base/strings/stringprintf.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace cloud_chrome::status {

namespace {

CloudStatusCheck MakeCheck(std::string_view label,
                           CloudStatusState state,
                           std::string_view detail,
                           std::string_view reason) {
  CloudStatusCheck check;
  check.label = std::string(label);
  check.state = state;
  check.detail = std::string(detail);
  check.reason = std::string(reason);
  return check;
}

std::string_view HolderLabel(CloudLeaseHolder holder) {
  switch (holder) {
    case CloudLeaseHolder::kHuman:
      return "Human";
    case CloudLeaseHolder::kAgent:
      return "Agent";
    case CloudLeaseHolder::kNone:
      return "no one";
  }
  return "no one";
}

std::string SpaceDetail(const CloudStatusInputs::ActiveSpace& space) {
  std::string detail = space.label + " — ";
  if (space.runtime_generation) {
    detail += base::StringPrintf(
        "runtime generation %llu",
        static_cast<unsigned long long>(*space.runtime_generation));
  } else {
    detail += "local Space, no cloud runtime yet";
  }
  if (space.lease_holder != CloudLeaseHolder::kNone) {
    detail += base::StringPrintf(
        ", %s holds control (epoch %llu%s)",
        HolderLabel(space.lease_holder).data(),
        static_cast<unsigned long long>(space.lease_epoch),
        space.lease_expired ? ", expired" : "");
  } else {
    detail += ", no active lease";
  }
  return detail;
}

void AppendCloudSandboxChecks(const CloudStatusInputs::CloudSandbox& sandbox,
                              std::vector<CloudStatusCheck>& checks) {
  using State = CloudStatusInputs::CloudSandbox::State;
  if (sandbox.system_id.empty()) {
    checks.push_back(MakeCheck(
        "System ID", CloudStatusState::kUnknown, "Not registered yet",
        "This install gets its system ID the first time you move a tab to the "
        "cloud. No sign-in is needed."));
  } else {
    checks.push_back(MakeCheck(
        "System ID", CloudStatusState::kPass, sandbox.system_id,
        "This install is registered with the CloudChromium service. Share "
        "this ID to get your cloud sandbox approved."));
  }
  switch (sandbox.state) {
    case State::kRunning: {
      const std::string origin = RedactEndpoint(sandbox.worker_origin);
      checks.push_back(MakeCheck(
          "Cloud sandbox", CloudStatusState::kPass,
          origin.empty() ? "Running" : origin,
          "Your cloud sandbox is running at the worker shown above."));
      break;
    }
    case State::kWaitlist:
      checks.push_back(MakeCheck(
          "Cloud sandbox", CloudStatusState::kFail, "Waiting for approval",
          sandbox.message.empty()
              ? "This install is on the waitlist. It starts once the "
                "operator approves the system ID above."
              : sandbox.message));
      break;
    case State::kError:
      checks.push_back(MakeCheck(
          "Cloud sandbox", CloudStatusState::kFail, "Unavailable",
          sandbox.message.empty() ? "The last Connect failed. Try again."
                                  : sandbox.message));
      break;
    case State::kNotConnected:
      checks.push_back(MakeCheck(
          "Cloud sandbox", CloudStatusState::kUnknown, "Not connected",
          "Nothing has asked for a cloud sandbox since the browser started. "
          "Right-click a tab and choose Move tab to Cloud."));
      break;
  }
}

void AppendAccountChecks(const CloudStatusInputs::Account& account,
                         std::vector<CloudStatusCheck>& checks) {
  if (account.signed_in) {
    checks.push_back(MakeCheck(
        "Account", CloudStatusState::kPass,
        account.display_name.empty() ? "Signed in" : account.display_name,
        "Signed in to your CloudChromium account. Cloud Spaces follow the "
        "account to every browser signed in to it."));
  } else {
    checks.push_back(MakeCheck(
        "Account", CloudStatusState::kUnknown, "Not signed in",
        "Signing in is optional. Without it this browser keeps working with "
        "its system ID."));
  }
  if (!account.signed_in) {
    checks.push_back(MakeCheck(
        "Linked", CloudStatusState::kUnknown, "No",
        "Sign in to link this browser to your account, so it reaches the "
        "account's cloud sandbox."));
  } else if (account.linked) {
    checks.push_back(MakeCheck(
        "Linked", CloudStatusState::kPass, "Yes",
        "This browser is linked to your account and reaches its cloud "
        "sandbox."));
  } else if (!account.link_error.empty()) {
    checks.push_back(MakeCheck("Linked", CloudStatusState::kFail, "No",
                               account.link_error));
  } else {
    checks.push_back(MakeCheck(
        "Linked", CloudStatusState::kUnknown,
        account.linking ? "Linking" : "No",
        "This browser is not linked to your account yet. It links the next "
        "time the browser starts or you sign in."));
  }
}

}  // namespace

std::vector<CloudStatusCheck> ComputeCloudStatusChecks(
    const CloudStatusInputs& inputs) {
  std::vector<CloudStatusCheck> checks;
  checks.reserve(9);

  // 1. Cloud browsing enabled.
  if (inputs.cloud_browsing_enabled) {
    checks.push_back(MakeCheck(
        "Cloud browsing", CloudStatusState::kPass, "Enabled",
        "Cloud browsing is on. Turn it off in chrome://settings/labs."));
  } else if (!inputs.computers.empty()) {
    checks.push_back(MakeCheck(
        "Cloud browsing", CloudStatusState::kUnknown, "Off",
        "Cloud browsing, our hosted computer, is off. Your own computers do "
        "not need it."));
  } else {
    checks.push_back(MakeCheck(
        "Cloud browsing", CloudStatusState::kFail, "Off",
        "Cloud browsing is off. Turn it on in chrome://settings/labs, then "
        "relaunch."));
  }

  // 2. Relaunch pending. No native state exists in this build.
  if (inputs.relaunch_pending.has_value()) {
    if (*inputs.relaunch_pending) {
      checks.push_back(MakeCheck(
          "Relaunch", CloudStatusState::kFail, "Relaunch needed",
          "Cloud browsing was just turned on. Relaunch once so every window "
          "starts with it."));
    } else {
      checks.push_back(MakeCheck(
          "Relaunch", CloudStatusState::kPass, "Up to date",
          "No relaunch is pending."));
    }
  } else {
    checks.push_back(MakeCheck(
        "Relaunch", CloudStatusState::kUnknown, "Unknown",
        "This build has no pending-relaunch state, so it cannot tell. If you "
        "just changed the Labs toggle, relaunch once."));
  }

  if (inputs.cloud_sandbox.has_value()) {
    AppendCloudSandboxChecks(*inputs.cloud_sandbox, checks);
  } else {
    // 3. Product sign-in. No native product session exists.
    if (inputs.signed_in.has_value()) {
      checks.push_back(MakeCheck(
          "Sign-in", *inputs.signed_in ? CloudStatusState::kPass
                                       : CloudStatusState::kFail,
          *inputs.signed_in ? "Signed in" : "Signed out",
          *inputs.signed_in
              ? "Signed in with the product auth server."
              : "Not signed in. Use the Sign in row in the command bar."));
    } else {
      checks.push_back(MakeCheck(
          "Sign-in", CloudStatusState::kUnknown, "Not available",
          "This build has no product sign-in state yet: sign-in is still a "
          "disabled placeholder in the command bar (SIGN_IN_UNAVAILABLE)."));
    }

    // 4. Control plane reachable. No native client exists.
    if (inputs.control_plane.has_value()) {
      const std::string endpoint =
          RedactEndpoint(inputs.control_plane->endpoint);
      checks.push_back(MakeCheck(
          "Control plane", CloudStatusState::kPass,
          endpoint.empty() ? "Reachable" : endpoint,
          "The control plane answered at the endpoint shown above."));
    } else {
      checks.push_back(MakeCheck(
          "Control plane", CloudStatusState::kUnknown, "Not configured",
          "This build has no control-plane client or endpoint, so there is "
          "nothing to reach. The hosted control plane is still scaffolding."));
    }
  }

  // The account and whether this install is linked to it.
  if (inputs.account.has_value()) {
    AppendAccountChecks(*inputs.account, checks);
  }

  // 5. Active Space, runtime generation and lease owner/epoch.
  if (!inputs.active_space.has_value()) {
    checks.push_back(MakeCheck(
        "Active Space", CloudStatusState::kFail, "No Space window",
        "This window is not a Space window. With Cloud browsing on, every "
        "normal window is a Space."));
  } else if (inputs.active_space->registered) {
    checks.push_back(MakeCheck(
        "Active Space", CloudStatusState::kPass,
        SpaceDetail(*inputs.active_space),
        "This window's Space is registered, with the runtime generation and "
        "control lease shown above. A local Space has no cloud runtime until "
        "it is paired."));
  } else {
    checks.push_back(MakeCheck(
        "Active Space", CloudStatusState::kUnknown,
        inputs.active_space->label,
        "This window is not a registered Space, so there is no runtime "
        "generation or control lease to show. Create a Space from the Spaces "
        "overview (toolbar Spaces button) for an isolated profile."));
  }

  // 6. Command bar available (QA-03).
  if (inputs.command_bar.has_value() && inputs.command_bar->available) {
    checks.push_back(MakeCheck(
        "Command bar", CloudStatusState::kPass, "Available",
        "The command bar of this window is ready. Open it with Cmd+T (macOS), "
        "Ctrl+T elsewhere, or the + button in the sidebar."));
  } else {
    checks.push_back(MakeCheck(
        "Command bar", CloudStatusState::kFail, "Unavailable",
        "The command bar of this window is not available, so Cmd+T opens a "
        "stock tab. Check the Labs toggle and make sure you are not forcing "
        "the bar off with --disable-features=CloudChromeCommandBar."));
  }

  // 7. Last error code. Nothing records one yet.
  if (inputs.last_error.has_value()) {
    checks.push_back(MakeCheck(
        "Last error", CloudStatusState::kFail, *inputs.last_error,
        "The most recent failing action reported the stable code shown "
        "above."));
  } else {
    checks.push_back(MakeCheck(
        "Last error", CloudStatusState::kUnknown, "None recorded",
        "This build records no last-error state, so there is no code to show. "
        "Failing actions report stable codes directly, for example "
        "LEASE_EXPIRED or AGENT_OWNS_SPACE in the command bar."));
  }

  for (const CloudStatusInputs::OwnComputer& computer : inputs.computers) {
    checks.push_back(MakeCheck(
        "Computer: " + computer.name, computer.state,
        computer.label + " \u00b7 " + computer.address, computer.reason));
  }

  return checks;
}

std::string RedactEndpoint(std::string_view endpoint) {
  const GURL url(endpoint);
  if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS() || !url.has_host()) {
    return std::string();
  }
  // The origin (scheme + host + effective port) drops userinfo, path, query
  // and fragment; the status page shows only where the service lives, never
  // any credentials or tenant path.
  return url::Origin::Create(url).Serialize();
}

}  // namespace cloud_chrome::status
