// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_SUGGESTION_SOURCE_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_SUGGESTION_SOURCE_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"

namespace cloud_chrome::command_bar {

// One URL or search match as the browser's autocomplete reported it, reduced
// to plain data so the pure model never links the omnibox. The production
// source copies fields faithfully; every policy decision (scheme allowlist,
// POST and keyword matches, duplicates, lease gate) is made here, in the pure
// model, where it is unit tested.
struct CommandBarSuggestion {
  // The match's destination URL.
  std::string destination_url;
  // AutocompleteMatch::contents (a URL for navigations, the search terms for
  // searches) and ::description (a page title or the search provider name).
  std::string contents;
  std::string description;
  bool is_search = false;
  // ui::PageTransition as an integer. Carried unchanged to the navigation so
  // typed/generated classification is preserved.
  uint32_t transition = 0;
  // Set when the match would need a POST body to open (not representable as a
  // plain URL navigation).
  bool has_post_content = false;
  // Set when the match originated in keyword mode.
  bool from_keyword = false;
};

// Streams suggestions for one query at a time. One source serves one show of
// the bar; the service creates it on show and destroys it on hide, so no
// controller, history lookup or network request outlives the bar.
class CommandBarSuggestionSource {
 public:
  // May run zero or more times per Start(), including synchronously from
  // inside Start(). Each call carries the complete current list, replacing the
  // previous one. Never runs after Stop() or destruction.
  using ResultsCallback =
      base::RepeatingCallback<void(std::vector<CommandBarSuggestion>)>;

  virtual ~CommandBarSuggestionSource() = default;

  // Supersedes any query in flight.
  virtual void Start(std::string_view text, ResultsCallback callback) = 0;
  virtual void Stop() = 0;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_SUGGESTION_SOURCE_H_
