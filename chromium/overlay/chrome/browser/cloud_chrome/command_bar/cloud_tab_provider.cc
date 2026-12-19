// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/cloud_tab_provider.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

#include "base/strings/strcat.h"

namespace cloud_chrome::command_bar {

namespace {

constexpr char kUntitledCloudSpace[] = "Cloud Space";

CommandBarRow MakeStatusRow(CommandBarDisabledReason reason,
                            std::string title,
                            std::string subtitle,
                            std::string explanation,
                            const std::string& space_id) {
  CommandBarRow row;
  row.item.kind = CommandBarItemKind::kStatus;
  row.item.title = std::move(title);
  row.item.subtitle = std::move(subtitle);
  row.item.space_id = space_id;
  row.item.location = CommandBarLocation::kCloud;
  row.item.enabled = false;
  row.item.disabled_reason = reason;
  row.item.disabled_explanation = std::move(explanation);
  return row;
}

// The status row for a result that carries no listing.
CommandBarRow MakeResultStatusRow(CloudTabsStatus status,
                                  const std::string& space_id) {
  switch (status) {
    case CloudTabsStatus::kNotSignedIn:
      return MakeStatusRow(CommandBarDisabledReason::kNotSignedIn,
                           "Sign in to see cloud tabs",
                           "No product session for this profile.",
                           "Cloud tabs need a signed-in product session.",
                           space_id);
    case CloudTabsStatus::kSessionExpired:
      return MakeStatusRow(CommandBarDisabledReason::kSessionExpired,
                           "Your sign-in expired",
                           "Cloud tabs are hidden until you sign in again.",
                           "The product session was rejected as expired or "
                           "revoked.",
                           space_id);
    case CloudTabsStatus::kAgentHoldsLease:
      return MakeStatusRow(
          CommandBarDisabledReason::kPagesUnavailableAgentControl,
          "Cloud tabs are hidden while an agent is controlling the Space",
          "The tab list is only available to the current lease holder.",
          "Take over the Space, or wait for the agent to hand it back.",
          space_id);
    case CloudTabsStatus::kRuntimeReplaced:
      return MakeStatusRow(CommandBarDisabledReason::kRuntimeReplaced,
                           "This cloud Space's runtime was replaced",
                           "Cloud tabs from the previous runtime are hidden.",
                           "They return once the new runtime is listed.",
                           space_id);
    case CloudTabsStatus::kProviderDisabled:
      return MakeStatusRow(
          CommandBarDisabledReason::kCloudTabsUnavailable,
          "Cloud tabs are not available yet",
          "This browser has no product session to read cloud tabs.",
          "Cloud tab listing is disabled until the browser can hold a "
          "product session.",
          space_id);
    case CloudTabsStatus::kUnavailable:
    case CloudTabsStatus::kOk:
      break;
  }
  return MakeStatusRow(CommandBarDisabledReason::kCloudTabsUnavailable,
                       "Cloud tabs could not be loaded",
                       "The cloud tab list is unavailable.",
                       "Try again later.", space_id);
}

// The disabled reason that stops a tab whose runtime is up from being opened,
// in precedence order: expired, reconnecting, no activation path.
CommandBarDisabledReason TabReason(CloudViewerState state,
                                   bool can_open_viewer) {
  if (state == CloudViewerState::kExpired) {
    return CommandBarDisabledReason::kCloudViewerExpired;
  }
  if (state == CloudViewerState::kReconnecting) {
    return CommandBarDisabledReason::kCloudViewerReconnecting;
  }
  if (!can_open_viewer) {
    return CommandBarDisabledReason::kCloudViewerUnavailable;
  }
  return CommandBarDisabledReason::kNone;
}

const char* ReasonLabel(CommandBarDisabledReason reason) {
  switch (reason) {
    case CommandBarDisabledReason::kCloudViewerExpired:
      return "Viewer session expired";
    case CommandBarDisabledReason::kCloudViewerReconnecting:
      return "Viewer reconnecting";
    default:
      return "";
  }
}

std::string ReasonExplanation(CommandBarDisabledReason reason) {
  switch (reason) {
    case CommandBarDisabledReason::kCloudViewerExpired:
      return "The viewer session for this tab expired. Open the Cloud tab "
             "viewer to connect again.";
    case CommandBarDisabledReason::kCloudViewerReconnecting:
      return "The viewer is reconnecting. Try again in a moment.";
    case CommandBarDisabledReason::kCloudViewerUnavailable:
      return "Opening the cloud viewer from the command bar is not available "
             "in this build yet.";
    default:
      return std::string();
  }
}

}  // namespace

std::vector<CommandBarRow> CloudTabProvider::Provide(
    const CommandBarProviderContext& context) const {
  std::vector<CommandBarRow> tab_rows;
  std::vector<CommandBarRow> status_rows;

  if (!context.cloud_tabs) {
    return tab_rows;
  }
  const CloudTabsResult& result = *context.cloud_tabs;
  const auto& binding = context.facts->binding;
  const bool all_spaces = context.scope == CommandBarScope::kAllSpaces;

  // A Space that is not paired has no cloud presence in its own scope, so the
  // default scope shows nothing at all, not even an explanation.
  if (!all_spaces && !binding) {
    return tab_rows;
  }

  if (result.status != CloudTabsStatus::kOk) {
    status_rows.push_back(
        MakeResultStatusRow(result.status, *context.current_space_id));
    return status_rows;
  }

  const bool can_open_viewer = context.environment->CanOpenCloudViewer();
  bool replaced_reported = false;

  for (const CloudSpaceListing& listing : result.spaces) {
    const bool is_own_space =
        binding && listing.space_id == binding->product_space_id;
    // Hidden by default: every other Space's tabs, name and state need the
    // explicit All Spaces scope, which this build never grants.
    if (!all_spaces && !is_own_space) {
      continue;
    }
    const std::string name = listing.space_name.empty()
                                 ? std::string(kUntitledCloudSpace)
                                 : listing.space_name;

    // A listing requested for a generation the window's binding has moved past
    // is stale: say so and show none of its titles.
    if (is_own_space &&
        listing.requested_runtime_generation != binding->runtime_generation) {
      if (!replaced_reported) {
        replaced_reported = true;
        status_rows.push_back(MakeResultStatusRow(
            CloudTabsStatus::kRuntimeReplaced, listing.space_id));
      }
      continue;
    }

    if (listing.runtime_state != CloudRuntimeState::kActive) {
      const bool failed = listing.runtime_state == CloudRuntimeState::kFailed;
      status_rows.push_back(MakeStatusRow(
          failed ? CommandBarDisabledReason::kCloudRuntimeFailed
                 : CommandBarDisabledReason::kCloudRuntimeStopped,
          is_own_space ? (failed ? "Cloud runtime failed"
                                 : "Cloud runtime stopped")
                       : base::StrCat({name, failed ? ": runtime failed"
                                                    : ": runtime stopped"}),
          failed ? "The runtime for this Space failed."
                 : "The runtime for this Space is stopped.",
          "There are no tabs to view until the runtime is running again.",
          listing.space_id));
      continue;
    }

    // The window's own Space already has kOpenTab rows for these tabs.
    if (is_own_space) {
      continue;
    }

    for (const CloudTab& tab : listing.tabs) {
      if (!tab.open || tab.space_id != listing.space_id ||
          tab.runtime_generation != listing.requested_runtime_generation) {
        continue;
      }
      const std::string& title = tab.title.empty() ? tab.url : tab.title;
      const std::optional<int> score =
          context.query->Score(title, base::StrCat({tab.url, " ", name}));
      if (!score) {
        continue;
      }
      const CommandBarDisabledReason reason =
          TabReason(tab.viewer_state, can_open_viewer);
      const std::string label = ReasonLabel(reason);

      CommandBarRow row;
      row.item.kind = CommandBarItemKind::kCloudTab;
      row.item.title = title;
      row.item.subtitle =
          label.empty() ? base::StrCat({name, " · ", tab.url})
                        : base::StrCat({name, " · ", label, " · ", tab.url});
      // No favicon URL: a lookup would send this cloud tab's URL to the local
      // profile's favicon service.
      row.item.space_id = listing.space_id;
      row.item.location = CommandBarLocation::kCloud;
      row.item.enabled = reason == CommandBarDisabledReason::kNone;
      row.item.disabled_reason = reason;
      row.item.disabled_explanation = ReasonExplanation(reason);
      row.cloud = CloudViewerTarget{
          .space_id = listing.space_id,
          .page_id = tab.page_id,
          .runtime_generation = tab.runtime_generation,
          .document_generation = tab.document_generation,
      };
      row.score = *score;
      tab_rows.push_back(std::move(row));
    }
  }

  std::stable_sort(tab_rows.begin(), tab_rows.end(),
                   [](const CommandBarRow& a, const CommandBarRow& b) {
                     return a.score < b.score;
                   });
  if (tab_rows.size() > kMaxRows) {
    tab_rows.resize(kMaxRows);
  }
  for (CommandBarRow& row : status_rows) {
    tab_rows.push_back(std::move(row));
  }
  return tab_rows;
}

}  // namespace cloud_chrome::command_bar
