// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/all_spaces_tab_provider.h"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <utility>

#include "base/strings/strcat.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"

namespace cloud_chrome::command_bar {

namespace {

constexpr char kUntitledSpace[] = "Untitled Space";

std::string ExplainOtherSpaceDenial(CommandBarDisabledReason reason) {
  switch (reason) {
    case CommandBarDisabledReason::kAgentOwnsSpace:
      return "An agent is controlling that Space, so the bar will not switch "
             "to its tabs.";
    case CommandBarDisabledReason::kLeaseExpired:
      return "That Space's control lease expired. Switching to its tabs "
             "resumes when a new lease is applied.";
    case CommandBarDisabledReason::kRuntimeReplaced:
      return "That Space's runtime was replaced. Switching to its tabs "
             "resumes when the new control lease is applied.";
    default:
      return "Switching to this Space's tabs is paused.";
  }
}

}  // namespace

std::vector<CommandBarRow> AllSpacesTabProvider::Provide(
    const CommandBarProviderContext& context) const {
  std::vector<CommandBarRow> rows;
  if (context.scope != CommandBarScope::kAllSpaces) {
    return rows;
  }
  // The TARGET Space's own lease decides whether its tab can be activated;
  // the current Space's lease plays no part. One evaluation per Space.
  std::map<std::string, CommandBarLeaseDecision> decisions;
  for (const CommandBarEnvironment::OtherSpaceTab& tab :
       context.environment->ListOtherSpaceTabs()) {
    // Defense in depth: the current Space's tabs are the open_tab rows.
    if (tab.space_id == *context.current_space_id) {
      continue;
    }
    const std::string& title = tab.title.empty() ? tab.url : tab.title;
    const std::string space_name =
        tab.space_name.empty() ? kUntitledSpace : tab.space_name;
    // The Space name is searchable, so "work" finds the tabs of Work.
    std::optional<int> score =
        context.query->Score(title, base::StrCat({tab.url, " ", space_name}));
    if (!score) {
      continue;
    }
    CommandBarRow row;
    row.item.kind = CommandBarItemKind::kOtherSpaceTab;
    row.item.same_profile = tab.same_profile;
    row.item.reusable = tab.reusable;
    row.item.title = title;
    row.item.subtitle = tab.url;
    // Left empty on purpose: the page uses `url` for favicon lookup, and a
    // URL of one Space must not be looked up in another Space's profile.
    row.item.space_id = tab.space_id;
    row.item.space_label = space_name;
    row.item.location = CommandBarLocation::kLocal;
    auto decision = decisions.find(tab.space_id);
    if (decision == decisions.end()) {
      decision = decisions
                     .emplace(tab.space_id,
                              CommandBarLeasePolicy::Evaluate(
                                  context.environment->GetLeaseFactsForSpace(
                                      tab.space_id),
                                  CommandBarAction::kSwitchOtherSpaceTab))
                     .first;
    }
    // Rendered state only; Execute re-evaluates on fresh facts. A denial
    // keeps the row visible so the user sees why, never hides it. A target
    // that is no longer registered is not a lease denial: it stays as listed
    // and Execute reports TARGET_GONE.
    if (!decision->second.allowed &&
        decision->second.error == CommandBarErrorCode::kRowDisabled) {
      row.item.enabled = false;
      row.item.disabled_reason = decision->second.reason;
      row.item.disabled_explanation =
          ExplainOtherSpaceDenial(decision->second.reason);
    }
    row.tab_id = tab.tab_id;
    row.score = *score;
    row.last_active = tab.last_active;
    rows.push_back(std::move(row));
  }

  std::stable_sort(rows.begin(), rows.end(),
                   [](const CommandBarRow& a, const CommandBarRow& b) {
                     if (a.score != b.score) {
                       return a.score < b.score;
                     }
                     return a.last_active > b.last_active;
                   });
  if (rows.size() > kMaxRows) {
    rows.resize(kMaxRows);
  }
  return rows;
}

}  // namespace cloud_chrome::command_bar
