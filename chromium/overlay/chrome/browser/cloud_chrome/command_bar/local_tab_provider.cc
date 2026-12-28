// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/local_tab_provider.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace cloud_chrome::command_bar {

std::vector<CommandBarRow> LocalTabProvider::Provide(
    const CommandBarProviderContext& context) const {
  std::vector<CommandBarRow> rows;
  for (const CommandBarEnvironment::OpenTab& tab :
       context.environment->ListOpenTabs()) {
    // A tab with no title is identified by its URL.
    const std::string& title = tab.title.empty() ? tab.url : tab.title;
    std::optional<int> score = context.query->Score(title, tab.url);
    if (!score) {
      continue;
    }
    CommandBarRow row;
    row.item.kind = CommandBarItemKind::kOpenTab;
    row.item.pinned = tab.pinned;
    row.item.same_profile = true;
    row.item.reusable = tab.reusable;
    row.item.title = title;
    row.item.subtitle = tab.url;
    row.item.url = tab.url;
    row.item.space_id = *context.current_space_id;
    row.item.location = CommandBarLocation::kLocal;
    row.tab_id = tab.tab_id;
    row.score = *score;
    row.last_active = tab.last_active;
    rows.push_back(std::move(row));
  }

  // Best match first; within a match class, most recently used first. A stable
  // sort keeps the tab-strip order for tabs with identical recency.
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
