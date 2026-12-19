// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestions.h"

#include <set>
#include <utility>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"
#include "url/gurl.h"

namespace cloud_chrome::command_bar {

bool IsAllowedSuggestionUrl(std::string_view url) {
  const GURL gurl(url);
  return gurl.is_valid() && gurl.SchemeIsHTTPOrHTTPS() && gurl.has_host() &&
         !gurl.has_username() && !gurl.has_password();
}

std::vector<CommandBarRow> BuildSuggestionRows(
    const std::vector<CommandBarSuggestion>& suggestions,
    const CommandBarProviderContext& context) {
  std::vector<CommandBarRow> rows;

  // Open tabs of the current Space already have their own rows.
  std::set<GURL> seen;
  for (const CommandBarEnvironment::OpenTab& tab :
       context.environment->ListOpenTabs()) {
    seen.insert(GURL(tab.url));
  }

  const CommandBarLeaseDecision decision = CommandBarLeasePolicy::Evaluate(
      *context.facts, CommandBarAction::kHumanEffect);

  for (const CommandBarSuggestion& suggestion : suggestions) {
    if (rows.size() >= kMaxSuggestionRows) {
      break;
    }
    // A POST-backed match cannot be reopened as a plain URL, and keyword mode
    // is not supported by the bar.
    if (suggestion.has_post_content || suggestion.from_keyword) {
      continue;
    }
    if (!IsAllowedSuggestionUrl(suggestion.destination_url)) {
      continue;
    }
    const GURL destination(suggestion.destination_url);
    if (!seen.insert(destination).second) {
      continue;
    }

    CommandBarRow row;
    row.item.space_id = *context.current_space_id;
    row.item.location = CommandBarLocation::kLocal;
    if (suggestion.is_search) {
      row.item.kind = CommandBarItemKind::kSuggestionSearch;
      row.item.title = suggestion.contents;
      row.item.subtitle =
          suggestion.description.empty() ? "Search" : suggestion.description;
    } else {
      row.item.kind = CommandBarItemKind::kSuggestionUrl;
      row.item.title = suggestion.description.empty() ? suggestion.contents
                                                      : suggestion.description;
      row.item.subtitle = destination.spec();
      row.item.url = destination.spec();
    }
    if (row.item.title.empty()) {
      row.item.title = destination.spec();
    }

    // Rendered state only; Execute re-evaluates policy on fresh facts.
    if (!decision.allowed) {
      row.item.enabled = false;
      row.item.disabled_reason = decision.reason;
      row.item.disabled_explanation =
          "Opening new pages from the bar is paused for this Space.";
    }
    row.url = destination.spec();
    row.transition = suggestion.transition;
    rows.push_back(std::move(row));
  }
  return rows;
}

}  // namespace cloud_chrome::command_bar
