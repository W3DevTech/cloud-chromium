// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/move_tab_provider.h"

#include <optional>
#include <string>
#include <utility>

#include "base/strings/strcat.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_move.h"

namespace cloud_chrome::command_bar {

namespace {

constexpr char kMoveTitle[] = "Move this tab to a Cloud Space";
constexpr char kUntitledCloudSpace[] = "Untitled Cloud Space";

// The explicit limits of a move. Shown in the picker and while it runs, so the
// user is never led to expect more than a URL reopen.
constexpr char kLimitsNotice[] =
    "Only this page's address opens in the Cloud Space. Page state is not "
    "moved, and you may need to sign in to the site again there. This tab "
    "closes only after the new page is ready.";

CommandBarRow MakeRow(CommandBarItemKind kind,
                      std::string title,
                      std::string subtitle,
                      const std::string& space_id) {
  CommandBarRow row;
  row.item.kind = kind;
  row.item.title = std::move(title);
  row.item.subtitle = std::move(subtitle);
  row.item.space_id = space_id;
  row.item.location = CommandBarLocation::kCloud;
  return row;
}

void Disable(CommandBarRow& row,
             CommandBarDisabledReason reason,
             std::string explanation) {
  row.item.enabled = false;
  row.item.disabled_reason = reason;
  row.item.disabled_explanation = std::move(explanation);
}

std::string ExplainLeaseDenial(CommandBarDisabledReason reason) {
  switch (reason) {
    case CommandBarDisabledReason::kAgentOwnsSpace:
      return "An agent is controlling this Space. Take over to move a tab.";
    case CommandBarDisabledReason::kRuntimeReplaced:
      return "This Space's runtime was replaced; wait for a new control "
             "lease.";
    case CommandBarDisabledReason::kNotPaired:
      return "Pair this Space with your account to move a tab.";
    default:
      return "You need a current control lease on this Space to move a tab.";
  }
}

// An informational row; never executable.
CommandBarRow MakeInfo(std::string title,
                       std::string subtitle,
                       const std::string& space_id,
                       CommandBarDisabledReason reason =
                           CommandBarDisabledReason::kNone,
                       std::string explanation = std::string()) {
  CommandBarRow row = MakeRow(CommandBarItemKind::kStatus, std::move(title),
                              std::move(subtitle), space_id);
  row.item.enabled = false;
  row.item.disabled_reason = reason;
  row.item.disabled_explanation = std::move(explanation);
  return row;
}

std::string TabLabel(const MoveSourceTab& tab) {
  return tab.title.empty() ? tab.url : tab.title;
}

std::vector<CommandBarRow> ProvideEntry(
    const CommandBarProviderContext& context) {
  std::vector<CommandBarRow> rows;
  const MoveSessionView& move = *context.move;
  // Only a paired Space has a source Space on the server; an unpaired Space
  // gets no Move row at all, like the control rows.
  if (!move.source_present || !context.facts->binding) {
    return rows;
  }
  CommandBarRow row = MakeRow(
      CommandBarItemKind::kSpaceMoveTab, kMoveTitle,
      "Opens only this page's address in a Cloud Space. Page state is not "
      "moved.",
      *context.current_space_id);
  const CommandBarLeaseDecision decision = CommandBarLeasePolicy::Evaluate(
      *context.facts, CommandBarAction::kMoveTabToCloud);
  // Precedence: what the build cannot do at all, then the tab, then the lease.
  if (!move.source_available) {
    Disable(row, CommandBarDisabledReason::kMoveUnavailable,
            "Moving a tab needs a Cloud sign-in that the command bar cannot "
            "use yet. Use the Move panel on chrome://cloud-chrome-remote.");
  } else if (!move.current_tab || !IsMovableUrl(move.current_tab->url)) {
    Disable(row, CommandBarDisabledReason::kMoveNoEligibleTab,
            "Only http and https pages can move. Open a website tab first.");
  } else if (!decision.allowed) {
    Disable(row, decision.reason, ExplainLeaseDenial(decision.reason));
  }
  if (std::optional<int> score =
          context.query->Score(row.item.title, row.item.subtitle)) {
    row.score = *score;
    rows.push_back(std::move(row));
  }
  return rows;
}

CommandBarRow MakeDestinationRow(const MoveDestination& destination,
                                 const CommandBarProviderContext& context) {
  CommandBarRow row = MakeRow(
      CommandBarItemKind::kMoveDestination,
      destination.name.empty() ? kUntitledCloudSpace : destination.name,
      "Move this tab to this Cloud Space", destination.space_id);
  row.move = MoveDestinationRef{
      .space_id = destination.space_id,
      .runtime_generation = destination.runtime_generation,
      .epoch = destination.lease_epoch,
  };
  switch (EvaluateMoveDestination(destination, context.facts->now)) {
    case CommandBarDisabledReason::kNone:
      break;
    case CommandBarDisabledReason::kCloudRuntimeStopped:
      Disable(row, CommandBarDisabledReason::kCloudRuntimeStopped,
              "This Cloud Space is stopped. Start it before moving a tab "
              "there.");
      break;
    case CommandBarDisabledReason::kCloudRuntimeFailed:
      Disable(row, CommandBarDisabledReason::kCloudRuntimeFailed,
              "This Cloud Space failed. It cannot open pages right now.");
      break;
    default:
      Disable(row, CommandBarDisabledReason::kDestinationNotControlled,
              "Open this Cloud Space and take control of it first.");
      break;
  }
  return row;
}

CommandBarRow MakeBackRow(const std::string& space_id) {
  CommandBarRow row = MakeRow(CommandBarItemKind::kMoveBack, "Back",
                              "Return to the command bar", space_id);
  row.item.location = CommandBarLocation::kLocal;
  return row;
}

std::vector<CommandBarRow> ProvidePicker(
    const CommandBarProviderContext& context) {
  const MoveSessionView& move = *context.move;
  const std::string& space_id = *context.current_space_id;
  std::vector<CommandBarRow> rows;
  rows.push_back(MakeInfo(base::StrCat({"Move \"", TabLabel(move.tab),
                                        "\" to a Cloud Space"}),
                          kLimitsNotice, space_id));

  if (!move.destinations_loaded) {
    rows.push_back(MakeInfo("Loading your Cloud Spaces...", "", space_id));
  } else if (move.destinations.status != MoveDestinationsStatus::kOk) {
    switch (move.destinations.status) {
      case MoveDestinationsStatus::kNotSignedIn:
        rows.push_back(MakeInfo(
            "Sign in to see your Cloud Spaces", "", space_id,
            CommandBarDisabledReason::kNotSignedIn,
            "This profile has no product sign-in."));
        break;
      case MoveDestinationsStatus::kSessionExpired:
        rows.push_back(MakeInfo(
            "Your sign-in expired", "", space_id,
            CommandBarDisabledReason::kSessionExpired,
            "Sign in again to see your Cloud Spaces."));
        break;
      case MoveDestinationsStatus::kProviderDisabled:
        rows.push_back(MakeInfo(
            "Moving a tab is not available here yet", "", space_id,
            CommandBarDisabledReason::kMoveUnavailable,
            "The command bar has no Cloud sign-in to use."));
        break;
      default:
        rows.push_back(MakeInfo(
            "Could not load your Cloud Spaces", "", space_id,
            CommandBarDisabledReason::kMoveDestinationsUnavailable,
            "Check your connection and try again."));
        break;
    }
  } else {
    // Only Cloud Spaces the source returned, never the window's own Space.
    const std::string* own_product_space =
        context.facts->binding ? &context.facts->binding->product_space_id
                               : nullptr;
    std::vector<CommandBarRow> destinations;
    bool any_destination = false;
    for (const MoveDestination& destination : move.destinations.destinations) {
      if (!destination.cloud || destination.space_id.empty() ||
          (own_product_space && destination.space_id == *own_product_space)) {
        continue;
      }
      any_destination = true;
      CommandBarRow row = MakeDestinationRow(destination, context);
      if (std::optional<int> score =
              context.query->Score(row.item.title, "Cloud Space")) {
        row.score = *score;
        destinations.push_back(std::move(row));
      }
    }
    if (!any_destination) {
      rows.push_back(MakeInfo(
          "No Cloud Space to move to", "", space_id,
          CommandBarDisabledReason::kNoMoveDestination,
          "Create or join a Cloud Space, then try again."));
    }
    for (CommandBarRow& row : destinations) {
      rows.push_back(std::move(row));
    }
  }
  rows.push_back(MakeBackRow(space_id));
  return rows;
}

// The progress row for the current state. It always says whether the tab in
// this Space is still open, so a failure is never read as "moved".
CommandBarRow MakeProgressRow(const MoveSessionView& move,
                              const std::string& space_id) {
  const MoveTabProgress& progress = move.progress;
  const std::string destination =
      move.destination_name.empty() ? kUntitledCloudSpace
                                    : move.destination_name;
  std::string title;
  std::string subtitle;
  if (move.cancelling) {
    title = "Cancelling the move...";
    subtitle = "This tab stays open here.";
  } else if (move.retrying) {
    title = "Resuming the same move...";
    subtitle = "No second copy is created.";
  } else {
    switch (progress.state) {
      case MoveTabState::kCreating:
        title = "Starting the move...";
        subtitle = "This tab stays open here until the new page is ready.";
        break;
      case MoveTabState::kConnecting:
        title = base::StrCat({"Connecting to ", destination, "..."});
        subtitle = "This tab stays open here until the new page is ready.";
        break;
      case MoveTabState::kOpening:
        title = base::StrCat({"Opening the page in ", destination, "..."});
        subtitle = "This tab stays open here until the new page is ready.";
        break;
      case MoveTabState::kReady:
        title = base::StrCat({"Ready in ", destination});
        switch (progress.source_state) {
          case MoveSourceState::kClosed:
            subtitle = "The page opened there and this tab was closed.";
            break;
          case MoveSourceState::kOpen:
            subtitle = progress.finished
                           ? "The page opened there. This tab is still open "
                             "here."
                           : "The page opened there. This tab is closing...";
            break;
          case MoveSourceState::kUnknown:
            subtitle =
                "The page opened there. Check this tab before closing it.";
            break;
        }
        break;
      case MoveTabState::kFailed:
        title = "The move failed";
        subtitle = progress.source_state == MoveSourceState::kOpen
                       ? "This tab stays open here."
                       : "Check this tab before trying again.";
        break;
      case MoveTabState::kUncertain:
        title = "The result is not confirmed";
        subtitle =
            "Retry resumes the same move. This tab is not closed until the "
            "new page is confirmed.";
        break;
      case MoveTabState::kCancelled:
        title = "The move was cancelled";
        subtitle = progress.source_state == MoveSourceState::kOpen
                       ? "This tab stays open here."
                       : "Check this tab before trying again.";
        break;
    }
  }
  CommandBarRow row = MakeInfo(std::move(title), std::move(subtitle), space_id);
  if (!move.cancelling && !move.retrying) {
    row.item.move_state = std::string(MoveTabStateName(progress.state));
    if (progress.state == MoveTabState::kFailed ||
        progress.state == MoveTabState::kUncertain) {
      row.item.disabled_reason =
          progress.failure != CommandBarDisabledReason::kNone
              ? progress.failure
              : CommandBarDisabledReason::kMoveFailed;
    }
  } else {
    row.item.move_state = move.cancelling ? "cancelling" : "retrying";
  }
  return row;
}

std::vector<CommandBarRow> ProvideRunning(
    const CommandBarProviderContext& context) {
  const MoveSessionView& move = *context.move;
  const std::string& space_id = *context.current_space_id;
  std::vector<CommandBarRow> rows;
  rows.push_back(MakeInfo(base::StrCat({"Move \"", TabLabel(move.tab),
                                        "\" to a Cloud Space"}),
                          kLimitsNotice, space_id));
  rows.push_back(MakeProgressRow(move, space_id));

  const bool busy = move.cancelling || move.retrying;
  if (!busy && !IsSettledMove(move.progress) &&
      (move.progress.retryable ||
       move.progress.state == MoveTabState::kUncertain)) {
    rows.push_back(MakeRow(CommandBarItemKind::kMoveRetry, "Retry the same move",
                           "Resumes this move without creating another",
                           space_id));
  }
  if (!busy && IsCancellableMoveState(move.progress.state)) {
    rows.push_back(MakeRow(CommandBarItemKind::kMoveCancel, "Cancel the move",
                           "This tab stays open here", space_id));
  }
  if (IsSettledMove(move.progress)) {
    rows.push_back(MakeBackRow(space_id));
  }
  for (CommandBarRow& row : rows) {
    if (row.item.kind == CommandBarItemKind::kMoveRetry ||
        row.item.kind == CommandBarItemKind::kMoveCancel) {
      row.item.location = CommandBarLocation::kLocal;
    }
  }
  return rows;
}

}  // namespace

std::vector<CommandBarRow> MoveTabProvider::Provide(
    const CommandBarProviderContext& context) const {
  if (!context.move) {
    return {};
  }
  switch (context.move->stage) {
    case MoveSessionView::Stage::kNone:
      return ProvideEntry(context);
    case MoveSessionView::Stage::kPicking:
      return ProvidePicker(context);
    case MoveSessionView::Stage::kRunning:
      return ProvideRunning(context);
  }
  return {};
}

}  // namespace cloud_chrome::command_bar
