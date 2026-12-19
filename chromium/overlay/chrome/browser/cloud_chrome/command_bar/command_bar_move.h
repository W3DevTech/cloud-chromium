// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_MOVE_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_MOVE_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"

namespace cloud_chrome::command_bar {

// Plain data for "Move this tab to a Cloud Space". A move is the existing
// URL-only transfer (outer repo services/control-plane/src/transfers.ts,
// packages/contracts/src/transfer.ts): the destination Space opens the tab's
// address, and the source tab closes only after the destination is ready. No
// page state, JavaScript state or login migrates. The bar adds no transfer
// phase and changes none; it only presents the phases and asks a
// MoveTabSource, which owns the session and the wire protocol, to run them.
//
// This file never links networking or a product session.

// What the user sees while a move runs. Derived from the transfer phase (see
// MoveTabStateFromTransferPhase), never invented by the bar.
enum class MoveTabState {
  // The transfer exists (phase `requested`).
  kCreating,
  // The destination runtime is being allocated and connected
  // (`destination_allocating`).
  kConnecting,
  // The destination is navigating to the URL (`opening`).
  kOpening,
  // The destination confirmed the page (`ready`, `source_close_requested`,
  // `completed`).
  kReady,
  // The transfer failed (`failed`); see MoveTabProgress::source_state.
  kFailed,
  // The outcome is not confirmed (the contracts' `uncertain` outcome, which is
  // separate from the phase). Retrying resumes the SAME transfer.
  kUncertain,
  // The transfer was cancelled (`cancelled`).
  kCancelled,
};

// Stable code for a state: "creating", "connecting", "opening", "ready",
// "failed", "uncertain", "cancelled". These strings are the page contract.
std::string_view MoveTabStateName(MoveTabState state);

// Maps a contracts `TransferPhase` string to the state the bar shows. nullopt
// for an unknown phase, which the bar must treat as "not confirmed". Pinned by
// a unit test so a phase change in the outer contracts cannot silently change
// what the bar says.
std::optional<MoveTabState> MoveTabStateFromTransferPhase(
    std::string_view phase);

// Contracts `TransferSourceState`: whether the tab in this Space is still
// open. The bar never closes the source tab itself; the transfer does, after
// the destination is ready.
enum class MoveSourceState {
  kOpen,
  kClosed,
  kUnknown,
};

// Whether the move can still be cancelled from the bar (before the destination
// is ready).
bool IsCancellableMoveState(MoveTabState state);

// A tab the user may move. Captured from the window's active tab at render
// time and re-read at execute time.
struct MoveSourceTab {
  // Opaque to the service; the environment resolves it back to a tab.
  int32_t tab_id = 0;
  std::string title;
  std::string url;
};

// True for a page a move can carry: http or https with a host and no embedded
// credentials. The transfer is URL reopen only, so nothing else makes sense.
bool IsMovableUrl(std::string_view url);

// How the server describes a destination (`GET /product/spaces`, filtered
// server side to the Spaces the signed-in user may access), reduced to what
// eligibility needs. The bar never lists a Space the source did not return.
enum class MoveDestinationLifecycle {
  kActive,
  kStopped,
  kFailed,
};

enum class MoveLeaseHolder {
  kNone,
  kHuman,
  kAgent,
};

struct MoveDestination {
  std::string space_id;
  std::string name;
  // location == "cloud". A local Space is never a destination.
  bool cloud = true;
  MoveDestinationLifecycle lifecycle = MoveDestinationLifecycle::kActive;
  uint64_t runtime_generation = 0;
  MoveLeaseHolder lease_holder = MoveLeaseHolder::kNone;
  // The lease's principal is the signed-in subject.
  bool lease_held_by_you = false;
  uint64_t lease_epoch = 0;
  uint64_t lease_runtime_generation = 0;
  base::Time lease_expires_at;
};

// Why a destination can or cannot be used right now. kNone: usable.
// Evaluated at render time and again at execute time on fresh facts, with the
// same rule the viewer's Move panel applies: the runtime is active, and the
// user holds a live human lease at the destination's current generation.
CommandBarDisabledReason EvaluateMoveDestination(
    const MoveDestination& destination,
    base::Time now);

enum class MoveDestinationsStatus {
  kOk,
  // No source is wired in this build (the browser has no product session).
  kProviderDisabled,
  // Transport failure or any error the bar cannot classify.
  kUnavailable,
  kNotSignedIn,
  kSessionExpired,
};

struct MoveDestinationsResult {
  MoveDestinationsStatus status = MoveDestinationsStatus::kProviderDisabled;
  std::vector<MoveDestination> destinations;
};

struct MoveDestinationsRequest {
  // The window's own product Space, so the source can leave it out.
  std::string source_product_space_id;
};

// The source Space's control lease as the native registry holds it, captured
// at the moment the user chose the destination. The source must send
// `epoch` and `runtime_generation` unchanged so the server can reject a stale
// lease, and must refuse when `principal_id` is not the session's subject.
struct MoveSourceLease {
  std::string product_space_id;
  std::string principal_id;
  uint64_t epoch = 0;
  uint64_t runtime_generation = 0;
};

struct MoveTabRequest {
  // Stable for the whole move: every retry, status check and cancel names the
  // same id, so the server resumes one transfer and never creates a second
  // destination tab. A new id exists only for a new move.
  std::string transfer_id;
  MoveSourceTab source;
  MoveSourceLease source_lease;
  std::string destination_space_id;
  // What the bar showed: the destination's runtime generation and lease epoch.
  // Sent unchanged so a destination that moved on is rejected server side.
  uint64_t destination_runtime_generation = 0;
  uint64_t destination_epoch = 0;
};

// One report of a move's state. The source sends one whenever the transfer
// changes, and again for every retry or cancel.
struct MoveTabProgress {
  MoveTabState state = MoveTabState::kCreating;
  MoveSourceState source_state = MoveSourceState::kOpen;
  // The same move can be resumed (an uncertain outcome, or a failure the
  // server marks retryable).
  bool retryable = false;
  // The transfer reached a terminal phase (completed, failed, cancelled). A
  // kReady report with finished == false means the destination is ready and
  // the source close is still in progress.
  bool finished = false;
  // Why a move failed; kNone otherwise. Stable code shown in the failed row.
  CommandBarDisabledReason failure = CommandBarDisabledReason::kNone;
};

// True once nothing more can happen to the move from the user's side.
bool IsSettledMove(const MoveTabProgress& progress);

// What a kMoveDestination row captured when it was rendered: the destination's
// generation and lease epoch as the listing showed them. The service resolves
// it from its token table and re-checks it against the newest listing; the
// page never sees or supplies it.
struct MoveDestinationRef {
  std::string space_id;
  uint64_t runtime_generation = 0;
  uint64_t epoch = 0;
};

// The Move state the rows are built from. Owned by the service; providers only
// read it.
struct MoveSessionView {
  enum class Stage {
    // Normal rows. The Move row may be offered.
    kNone,
    // The Move picker: choose a destination.
    kPicking,
    // One move was started and its progress is shown.
    kRunning,
  };

  // A MoveTabSource exists for this show (the cloud rows flag is on). Without
  // one, no Move row exists at all.
  bool source_present = false;
  // MoveTabSource::IsAvailable().
  bool source_available = false;
  // The window's active tab right now, if any.
  std::optional<MoveSourceTab> current_tab;

  Stage stage = Stage::kNone;
  // Picking and running: the tab the user chose to move.
  MoveSourceTab tab;
  bool destinations_loaded = false;
  MoveDestinationsResult destinations;
  // Running: the destination the user chose.
  std::string destination_space_id;
  std::string destination_name;
  // Running: the latest report from the source.
  MoveTabProgress progress;
  // A retry or cancel was sent and no report has answered it yet.
  bool retrying = false;
  bool cancelling = false;
};

// Moves a tab to a Cloud Space for one show of the bar. The service creates it
// on show and stops it on hide. All calls are asynchronous and may call back
// synchronously. A source never runs a callback after Stop() or destruction.
//
// The source owns the product session, the wire protocol and the idempotent
// transfer lifecycle. It must:
//  - send the transfer id, source and destination generations and epochs of
//    the request unchanged, and never a URL the user did not see: if the tab's
//    address or document changed since the request was made, fail with
//    kMoveSourceChanged and touch nothing;
//  - close the source tab only through the transfer's own source_close step,
//    after the destination is ready, and re-validate the tab generation
//    immediately before closing;
//  - leave the source tab open on every failure and cancellation, and say so
//    in `source_state`;
//  - never report a state the server did not report.
// The bar has no operation that closes a tab.
class MoveTabSource {
 public:
  using DestinationsCallback = base::OnceCallback<void(MoveDestinationsResult)>;
  using ProgressCallback = base::RepeatingCallback<void(MoveTabProgress)>;

  virtual ~MoveTabSource() = default;

  // Whether Start() can do anything in this build. False renders the Move row
  // disabled (MOVE_UNAVAILABLE) instead of letting the user begin something
  // that cannot run.
  virtual bool IsAvailable() const = 0;

  // Lists the Cloud Spaces the signed-in user may access.
  virtual void ListDestinations(const MoveDestinationsRequest& request,
                                DestinationsCallback callback) = 0;
  // Begins (or, for a transfer id the server already knows, resumes) the move.
  virtual void Start(const MoveTabRequest& request,
                     ProgressCallback callback) = 0;
  // Resumes the same transfer after an uncertain or retryable outcome.
  virtual void Retry(std::string_view transfer_id) = 0;
  // Asks the server to cancel the transfer. The server may refuse; the next
  // progress report is authoritative.
  virtual void Cancel(std::string_view transfer_id) = 0;
  // Stops delivering results of the in-flight listing and move. Does NOT
  // cancel a transfer the server already accepted: that stays idempotent by
  // id and is finished or cancelled explicitly. The source stays usable.
  virtual void Stop() = 0;
};

// The production source while no browser-side product session exists: it is
// unavailable, reads nothing and starts nothing. It exists so the Move row says
// why it cannot run instead of faking a destination or holding credentials.
class DisabledMoveTabSource : public MoveTabSource {
 public:
  DisabledMoveTabSource();
  ~DisabledMoveTabSource() override;

  // MoveTabSource:
  bool IsAvailable() const override;
  void ListDestinations(const MoveDestinationsRequest& request,
                        DestinationsCallback callback) override;
  void Start(const MoveTabRequest& request, ProgressCallback callback) override;
  void Retry(std::string_view transfer_id) override;
  void Cancel(std::string_view transfer_id) override;
  void Stop() override;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_MOVE_H_
