// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"

namespace cloud_chrome::command_bar {

std::string_view DisabledReasonCode(CommandBarDisabledReason reason) {
  switch (reason) {
    case CommandBarDisabledReason::kNone:
      return std::string_view();
    case CommandBarDisabledReason::kAgentOwnsSpace:
      return "AGENT_OWNS_SPACE";
    case CommandBarDisabledReason::kRuntimeReplaced:
      return "RUNTIME_REPLACED";
    case CommandBarDisabledReason::kTakeoverUnavailable:
      return "TAKEOVER_UNAVAILABLE";
    case CommandBarDisabledReason::kSignInUnavailable:
      return "SIGN_IN_UNAVAILABLE";
    case CommandBarDisabledReason::kCloudTabsUnavailable:
      return "CLOUD_TABS_UNAVAILABLE";
    case CommandBarDisabledReason::kNotSignedIn:
      return "NOT_SIGNED_IN";
    case CommandBarDisabledReason::kSessionExpired:
      return "SESSION_EXPIRED";
    case CommandBarDisabledReason::kPagesUnavailableAgentControl:
      return "PAGES_UNAVAILABLE_AGENT_CONTROL";
    case CommandBarDisabledReason::kCloudRuntimeStopped:
      return "CLOUD_RUNTIME_STOPPED";
    case CommandBarDisabledReason::kCloudRuntimeFailed:
      return "CLOUD_RUNTIME_FAILED";
    case CommandBarDisabledReason::kCloudViewerReconnecting:
      return "CLOUD_VIEWER_RECONNECTING";
    case CommandBarDisabledReason::kCloudViewerExpired:
      return "CLOUD_VIEWER_EXPIRED";
    case CommandBarDisabledReason::kCloudViewerUnavailable:
      return "CLOUD_VIEWER_UNAVAILABLE";
    case CommandBarDisabledReason::kNotPaired:
      return "NOT_PAIRED";
    case CommandBarDisabledReason::kLeaseExpired:
      return "LEASE_EXPIRED";
    case CommandBarDisabledReason::kMoveUnavailable:
      return "MOVE_UNAVAILABLE";
    case CommandBarDisabledReason::kMoveNoEligibleTab:
      return "MOVE_NO_ELIGIBLE_TAB";
    case CommandBarDisabledReason::kMoveDestinationsUnavailable:
      return "MOVE_DESTINATIONS_UNAVAILABLE";
    case CommandBarDisabledReason::kNoMoveDestination:
      return "NO_MOVE_DESTINATION";
    case CommandBarDisabledReason::kDestinationNotControlled:
      return "DESTINATION_NOT_CONTROLLED";
    case CommandBarDisabledReason::kMoveSourceChanged:
      return "SOURCE_CHANGED";
    case CommandBarDisabledReason::kMoveFailed:
      return "MOVE_FAILED";
  }
  return std::string_view();
}

std::string_view ErrorCodeName(CommandBarErrorCode code) {
  switch (code) {
    case CommandBarErrorCode::kOk:
      return "OK";
    case CommandBarErrorCode::kInvalidItem:
      return "INVALID_ITEM";
    case CommandBarErrorCode::kRowDisabled:
      return "ROW_DISABLED";
    case CommandBarErrorCode::kWindowGone:
      return "WINDOW_GONE";
    case CommandBarErrorCode::kTargetGone:
      return "TARGET_GONE";
    case CommandBarErrorCode::kScopeUnavailable:
      return "SCOPE_UNAVAILABLE";
    case CommandBarErrorCode::kBlockedUrl:
      return "BLOCKED_URL";
  }
  return std::string_view();
}

}  // namespace cloud_chrome::command_bar
