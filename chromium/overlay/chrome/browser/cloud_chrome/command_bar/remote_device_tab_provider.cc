// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/remote_device_tab_provider.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

#include "base/strings/strcat.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_move.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestions.h"

namespace cloud_chrome::command_bar {

namespace {

constexpr char kUntitledSpace[] = "Untitled Space";

// PAGE_TRANSITION_LINK: an address the user picked from a list.
constexpr uint32_t kLinkTransition = 0;

void Disable(CommandBarRow& row,
             CommandBarDisabledReason reason,
             std::string explanation) {
  row.item.enabled = false;
  row.item.disabled_reason = reason;
  row.item.disabled_explanation = std::move(explanation);
}

CommandBarRow MakeRow(CommandBarItemKind kind,
                      const CommandBarEnvironment::RemoteDeviceTab& tab,
                      const std::string& current_space_id) {
  const std::string& title = tab.title.empty() ? tab.url : tab.title;
  const std::string space_name =
      tab.space_name.empty() ? kUntitledSpace : tab.space_name;
  CommandBarRow row;
  row.item.kind = kind;
  row.item.title = title;
  // The device and Space the tab is open on. The address itself stays in the
  // token table.
  row.item.subtitle = base::StrCat({tab.device_name, " · ", space_name});
  // Left empty on purpose: the page looks favicons up in THIS window's profile,
  // and another device's address must not be looked up there.
  row.item.url.clear();
  row.item.space_id = current_space_id;
  row.item.space_label = RemoteDeviceTabProvider::kSectionLabel;
  row.item.location = CommandBarLocation::kLocal;
  row.url = tab.url;
  row.transition = kLinkTransition;
  return row;
}

}  // namespace

std::vector<CommandBarRow> RemoteDeviceTabProvider::Provide(
    const CommandBarProviderContext& context) const {
  std::vector<CommandBarRow> rows;
  const size_t max_tabs =
      context.query->empty() ? kMaxTabsEmptyQuery : kMaxTabsQuery;

  const CommandBarLeaseDecision open_decision = CommandBarLeasePolicy::Evaluate(
      *context.facts, CommandBarAction::kHumanEffect);

  // The Move rows exist only where the Move entry row would: a Move source for
  // this show and a Space paired with a product Space.
  const MoveSessionView* move = context.move;
  const bool offer_move =
      move && move->source_present && context.facts->binding.has_value();
  const CommandBarLeaseDecision move_decision =
      CommandBarLeasePolicy::Evaluate(*context.facts,
                                      CommandBarAction::kMoveTabToCloud);

  // Best match first; the snapshot order (device, Space, tab strip) within a
  // match class.
  struct Candidate {
    size_t index;
    int score;
  };
  const std::vector<CommandBarEnvironment::RemoteDeviceTab> remote_tabs =
      context.environment->ListRemoteDeviceTabs();
  std::vector<Candidate> candidates;
  for (size_t index = 0; index < remote_tabs.size(); ++index) {
    const CommandBarEnvironment::RemoteDeviceTab& tab = remote_tabs[index];
    // Only addresses the bar may open (http or https, no credentials); a bad
    // row of another device is dropped, never shown.
    if (!IsAllowedSuggestionUrl(tab.url)) {
      continue;
    }
    const std::string& title = tab.title.empty() ? tab.url : tab.title;
    const std::string space_name =
        tab.space_name.empty() ? kUntitledSpace : tab.space_name;
    // The device and Space names are searchable.
    const std::optional<int> score = context.query->Score(
        title, base::StrCat({tab.url, " ", tab.device_name, " ", space_name}));
    if (score) {
      candidates.push_back(Candidate{index, *score});
    }
  }
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const Candidate& a, const Candidate& b) {
                     return a.score < b.score;
                   });
  if (candidates.size() > max_tabs) {
    candidates.resize(max_tabs);
  }

  for (const Candidate& candidate : candidates) {
    const CommandBarEnvironment::RemoteDeviceTab& tab =
        remote_tabs[candidate.index];
    CommandBarRow open = MakeRow(CommandBarItemKind::kRemoteTab, tab,
                                 *context.current_space_id);
    // Rendered state only; Execute re-evaluates policy on fresh facts.
    if (!open_decision.allowed) {
      Disable(open, open_decision.reason,
              "Opening new pages from the bar is paused for this Space.");
    }
    open.score = candidate.score;
    rows.push_back(std::move(open));

    if (offer_move) {
      CommandBarRow move_row = MakeRow(CommandBarItemKind::kRemoteTabMove, tab,
                                       *context.current_space_id);
      // Precedence as for the Move entry row: what the build cannot do, then
      // the lease.
      if (!move->source_available) {
        Disable(move_row, CommandBarDisabledReason::kMoveUnavailable,
                "Moving a tab needs a Cloud sign-in that the command bar "
                "cannot use yet. Use the Move panel on "
                "chrome://cloud-chrome-remote.");
      } else if (!move_decision.allowed) {
        Disable(move_row, move_decision.reason,
                "You need a current control lease on this Space to move a "
                "tab.");
      }
      move_row.score = candidate.score;
      rows.push_back(std::move(move_row));
    }
  }
  return rows;
}

}  // namespace cloud_chrome::command_bar
