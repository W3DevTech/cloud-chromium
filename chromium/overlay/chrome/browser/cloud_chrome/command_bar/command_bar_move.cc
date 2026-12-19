// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_move.h"

#include <utility>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestions.h"

namespace cloud_chrome::command_bar {

std::string_view MoveTabStateName(MoveTabState state) {
  switch (state) {
    case MoveTabState::kCreating:
      return "creating";
    case MoveTabState::kConnecting:
      return "connecting";
    case MoveTabState::kOpening:
      return "opening";
    case MoveTabState::kReady:
      return "ready";
    case MoveTabState::kFailed:
      return "failed";
    case MoveTabState::kUncertain:
      return "uncertain";
    case MoveTabState::kCancelled:
      return "cancelled";
  }
  return std::string_view();
}

std::optional<MoveTabState> MoveTabStateFromTransferPhase(
    std::string_view phase) {
  if (phase == "requested") {
    return MoveTabState::kCreating;
  }
  if (phase == "destination_allocating") {
    return MoveTabState::kConnecting;
  }
  if (phase == "opening") {
    return MoveTabState::kOpening;
  }
  if (phase == "ready" || phase == "source_close_requested" ||
      phase == "completed") {
    return MoveTabState::kReady;
  }
  if (phase == "failed") {
    return MoveTabState::kFailed;
  }
  if (phase == "cancelled") {
    return MoveTabState::kCancelled;
  }
  return std::nullopt;
}

bool IsCancellableMoveState(MoveTabState state) {
  switch (state) {
    case MoveTabState::kCreating:
    case MoveTabState::kConnecting:
    case MoveTabState::kOpening:
      return true;
    case MoveTabState::kReady:
    case MoveTabState::kFailed:
    case MoveTabState::kUncertain:
    case MoveTabState::kCancelled:
      return false;
  }
  return false;
}

bool IsMovableUrl(std::string_view url) {
  return IsAllowedSuggestionUrl(url);
}

CommandBarDisabledReason EvaluateMoveDestination(
    const MoveDestination& destination,
    base::Time now) {
  switch (destination.lifecycle) {
    case MoveDestinationLifecycle::kStopped:
      return CommandBarDisabledReason::kCloudRuntimeStopped;
    case MoveDestinationLifecycle::kFailed:
      return CommandBarDisabledReason::kCloudRuntimeFailed;
    case MoveDestinationLifecycle::kActive:
      break;
  }
  // The same rule as the viewer's Move panel: a live human lease held by the
  // signed-in user at the destination's current runtime generation. A lease of
  // an older generation is not control of the runtime that would open the
  // page.
  if (destination.lease_holder != MoveLeaseHolder::kHuman ||
      !destination.lease_held_by_you ||
      destination.lease_runtime_generation != destination.runtime_generation ||
      destination.lease_expires_at <= now) {
    return CommandBarDisabledReason::kDestinationNotControlled;
  }
  return CommandBarDisabledReason::kNone;
}

bool IsSettledMove(const MoveTabProgress& progress) {
  switch (progress.state) {
    case MoveTabState::kCancelled:
      return true;
    case MoveTabState::kFailed:
      return !progress.retryable;
    case MoveTabState::kReady:
      return progress.finished;
    case MoveTabState::kUncertain:
    case MoveTabState::kCreating:
    case MoveTabState::kConnecting:
    case MoveTabState::kOpening:
      return false;
  }
  return false;
}

DisabledMoveTabSource::DisabledMoveTabSource() = default;
DisabledMoveTabSource::~DisabledMoveTabSource() = default;

bool DisabledMoveTabSource::IsAvailable() const {
  return false;
}

void DisabledMoveTabSource::ListDestinations(
    const MoveDestinationsRequest& request,
    DestinationsCallback callback) {
  MoveDestinationsResult result;
  result.status = MoveDestinationsStatus::kProviderDisabled;
  std::move(callback).Run(std::move(result));
}

void DisabledMoveTabSource::Start(const MoveTabRequest& request,
                                  ProgressCallback callback) {
  // Nothing is attempted. The row is disabled, so this is unreachable through
  // the bar; if it is ever reached it reports a failure with the source tab
  // open rather than pretending to move anything.
  MoveTabProgress progress;
  progress.state = MoveTabState::kFailed;
  progress.source_state = MoveSourceState::kOpen;
  progress.finished = true;
  progress.failure = CommandBarDisabledReason::kMoveUnavailable;
  callback.Run(progress);
}

void DisabledMoveTabSource::Retry(std::string_view transfer_id) {}
void DisabledMoveTabSource::Cancel(std::string_view transfer_id) {}
void DisabledMoveTabSource::Stop() {}

}  // namespace cloud_chrome::command_bar
