// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_SUGGESTIONS_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_SUGGESTIONS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_provider.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestion_source.h"

namespace cloud_chrome::command_bar {

// True for http and https URLs with a host and no embedded credentials,
// mirroring ConfirmOpenCrossSpaceUrl. javascript:, file:, data:, view-source:,
// chrome:, chrome-untrusted:, about: (including about:blank) and every other
// scheme are refused.
bool IsAllowedSuggestionUrl(std::string_view url);

// Upper bound on suggestion rows in one snapshot.
inline constexpr size_t kMaxSuggestionRows = 6;

// Turns raw suggestions into rows. Drops, never offers:
//  - destinations that fail IsAllowedSuggestionUrl (including
//    URL-what-you-typed matches for javascript: and friends),
//  - matches with POST content and keyword-mode matches,
//  - matches whose URL duplicates an open tab of the current Space (the tab
//    row already covers it) or an earlier suggestion.
// Rows are enabled only when policy P1 allows a human effect on `context.facts`
// right now; otherwise they are shown disabled with the policy's reason. The
// order of `suggestions` is preserved (the autocomplete ranking).
std::vector<CommandBarRow> BuildSuggestionRows(
    const std::vector<CommandBarSuggestion>& suggestions,
    const CommandBarProviderContext& context);

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_SUGGESTIONS_H_
