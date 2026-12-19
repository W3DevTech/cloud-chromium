// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/space_action_provider.h"

#include <optional>
#include <string>
#include <utility>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"

namespace cloud_chrome::command_bar {

namespace {

constexpr char kUntitledSpace[] = "Untitled Space";

// Appends `row` when the query matches its title or subtitle.
void AppendIfMatching(const CommandBarQuery& query,
                      CommandBarRow row,
                      std::vector<CommandBarRow>& rows) {
  std::optional<int> score =
      query.Score(row.item.title, row.item.subtitle);
  if (!score) {
    return;
  }
  row.score = *score;
  rows.push_back(std::move(row));
}

CommandBarRow MakeActionRow(CommandBarItemKind kind,
                            std::string title,
                            std::string subtitle,
                            const std::string& space_id) {
  CommandBarRow row;
  row.item.kind = kind;
  row.item.title = std::move(title);
  row.item.subtitle = std::move(subtitle);
  row.item.space_id = space_id;
  row.item.location = CommandBarLocation::kLocal;
  return row;
}

// Describes the CURRENT Space's lease in words. Presentation only.
std::string DescribeLease(const CommandBarLeaseFacts& facts) {
  if (CommandBarLeasePolicy::IsAgentControlled(facts)) {
    return "An agent is controlling this Space";
  }
  if (CommandBarLeasePolicy::IsHumanControlled(facts)) {
    return "You are controlling this Space";
  }
  const CommandBarLeaseDecision decision = CommandBarLeasePolicy::Evaluate(
      facts, CommandBarAction::kHumanEffect);
  if (decision.reason == CommandBarDisabledReason::kRuntimeReplaced) {
    return "This Space's runtime was replaced; waiting for a new lease";
  }
  if (decision.reason == CommandBarDisabledReason::kLeaseExpired) {
    return "This Space's control lease expired";
  }
  return "No active control lease";
}

}  // namespace

std::vector<CommandBarRow> SpaceActionProvider::Provide(
    const CommandBarProviderContext& context) const {
  std::vector<CommandBarRow> rows;

  if (context.environment->CanCreateLocalSpace()) {
    AppendIfMatching(
        *context.query,
        MakeActionRow(CommandBarItemKind::kSpaceNewLocal, "New local Space",
                      "Create an isolated local Space",
                      *context.current_space_id),
        rows);
  }

  for (const CommandBarEnvironment::SpaceInfo& space :
       context.environment->ListSpaces()) {
    if (space.space_id == *context.current_space_id) {
      continue;
    }
    CommandBarRow row = MakeActionRow(
        CommandBarItemKind::kSpaceSwitch,
        space.display_name.empty() ? kUntitledSpace : space.display_name,
        "Switch to Space", space.space_id);
    AppendIfMatching(*context.query, std::move(row), rows);
  }

  // Control rows are scoped to the window's own Space, and only exist for a
  // paired Space. The kind follows the lease holder; both are disabled.
  if (context.facts->binding) {
    const bool human = CommandBarLeasePolicy::IsHumanControlled(*context.facts);
    CommandBarRow row = MakeActionRow(
        human ? CommandBarItemKind::kSpaceHandback
              : CommandBarItemKind::kSpaceTakeover,
        human ? "Hand back this Space" : "Take over this Space",
        DescribeLease(*context.facts), *context.current_space_id);
    row.item.enabled = false;
    row.item.disabled_reason = CommandBarDisabledReason::kTakeoverUnavailable;
    row.item.disabled_explanation =
        "Take over and hand back are not available in this build yet.";
    AppendIfMatching(*context.query, std::move(row), rows);
  }

  CommandBarRow sign_in =
      MakeActionRow(CommandBarItemKind::kSignIn, "Sign in",
                    "Sign in to use cloud Spaces", *context.current_space_id);
  sign_in.item.enabled = false;
  sign_in.item.disabled_reason = CommandBarDisabledReason::kSignInUnavailable;
  sign_in.item.disabled_explanation =
      "Sign in is not available from the command bar yet.";
  AppendIfMatching(*context.query, std::move(sign_in), rows);

  return rows;
}

}  // namespace cloud_chrome::command_bar
