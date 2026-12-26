// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_STATUS_CLOUD_STATUS_MODEL_H_
#define CHROME_BROWSER_CLOUD_CHROME_STATUS_CLOUD_STATUS_MODEL_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cloud_chrome::status {

// Result of one checklist row. The status page renders exactly these three
// states; it does not derive its own.
enum class CloudStatusState {
  kPass,
  kFail,
  // The browser has no native datum for this row. The reason says why, so the
  // page never guesses and never invents a second status model.
  kUnknown,
};

// One row of chrome://cloud-chrome-status. `label` is stable and used by the
// page and browser tests. `detail` is the short value (may be empty). `reason`
// is a plain-language explanation plus the next action, always set.
struct CloudStatusCheck {
  std::string label;
  CloudStatusState state = CloudStatusState::kUnknown;
  std::string detail;
  std::string reason;
};

// Who holds a Space's control lease. Mirrors the Spaces lease contract without
// depending on the browser-process registry so the mapping stays unit testable.
enum class CloudLeaseHolder {
  kNone,
  kHuman,
  kAgent,
};

// Everything the checklist needs for one window. The provider fills this from
// existing native state; the mapping below is pure.
struct CloudStatusInputs {
  // chrome://settings/labs Cloud browsing (or --enable-cloud-browsing).
  bool cloud_browsing_enabled = false;

  // Relaunch pending. This build has no such native state, so the provider
  // leaves it empty and the mapping reports unknown.
  std::optional<bool> relaunch_pending;

  // Product sign-in. This build has no product session, so this stays empty.
  std::optional<bool> signed_in;

  // Control plane. This build has no control-plane client, so this stays
  // empty. A non-empty endpoint is shown redacted.
  struct ControlPlane {
    std::string endpoint;
  };
  std::optional<ControlPlane> control_plane;

  // The install's cloud sandbox (D6). Present whenever the browser has a
  // launcher client; it then replaces the Sign-in and Control plane rows,
  // because an install is identified by its system ID instead of a sign-in.
  struct CloudSandbox {
    enum class State { kNotConnected, kWaitlist, kRunning, kError };
    std::string system_id;  // Empty before the first Connect.
    State state = State::kNotConnected;
    std::string message;    // kWaitlist / kError.
    std::string worker_origin;  // kRunning.
  };
  std::optional<CloudSandbox> cloud_sandbox;

  // The browser-wide CloudChromium account (design 04-account-sync). Present
  // whenever the browser has the account service; signing in is optional, so
  // "not signed in" is not a failure.
  struct Account {
    bool signed_in = false;
    // The email, or the account subject when the server did not send one.
    std::string display_name;
    // This install is linked to the account (it reaches the account's sandbox).
    bool linked = false;
    // Why the last link attempt failed; empty when none failed.
    std::string link_error;
    // A link request is running.
    bool linking = false;
  };
  std::optional<Account> account;

  // The Space window the status page is open in.
  struct ActiveSpace {
    // Display name of the Space (never a raw Space id).
    std::string label;
    // True when the window owns a registered Space (SP-05: one Space per
    // window, so every registered Space window reports its own Space).
    bool registered = false;
    // Present only when the Space is paired with a product Space, which is
    // what assigns a runtime generation.
    std::optional<uint64_t> runtime_generation;
    CloudLeaseHolder lease_holder = CloudLeaseHolder::kNone;
    uint64_t lease_epoch = 0;
    bool lease_active = false;
    bool lease_expired = false;
  };
  // Absent when the embedding window is not a Space window at all.
  std::optional<ActiveSpace> active_space;

  // The window's Space-aware command bar (QA-03).
  struct CommandBar {
    bool available = false;
  };
  std::optional<CommandBar> command_bar;

  // The person's own computers this profile has added. They need neither
  // Cloud browsing nor the CloudChromium service.
  struct OwnComputer {
    std::string name;
    std::string address;  // The address only: no port, no path.
    CloudStatusState state = CloudStatusState::kUnknown;
    std::string label;   // "Connected", "Asleep or offline".
    std::string reason;  // What it means and what to do.
  };
  std::vector<OwnComputer> computers;

  // Last error code. Nothing in this build records one, so this stays empty.
  std::optional<std::string> last_error;
};

// Maps browser state to the status checklist. Pure: no I/O, no globals. This
// is the single status model; the WebUI only renders the result.
std::vector<CloudStatusCheck> ComputeCloudStatusChecks(
    const CloudStatusInputs& inputs);

// Redacts a configured control-plane endpoint for display: keeps the scheme
// and host, drops userinfo, path, query and fragment. Returns an empty string
// for anything that is not a parseable absolute URL.
std::string RedactEndpoint(std::string_view endpoint);

}  // namespace cloud_chrome::status

#endif  // CHROME_BROWSER_CLOUD_CHROME_STATUS_CLOUD_STATUS_MODEL_H_
