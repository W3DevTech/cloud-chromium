// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/autocomplete_suggestion_mapping.h"

#include <utility>

#include "base/strings/utf_string_conversions.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/omnibox/browser/autocomplete_provider.h"
#include "components/omnibox/browser/autocomplete_result.h"

namespace cloud_chrome::command_bar {

int AllowedAutocompleteProviderTypes() {
  return AutocompleteProvider::TYPE_HISTORY_QUICK |
         AutocompleteProvider::TYPE_HISTORY_URL |
         AutocompleteProvider::TYPE_BOOKMARK |
         AutocompleteProvider::TYPE_SHORTCUTS |
         AutocompleteProvider::TYPE_SEARCH |
         AutocompleteProvider::TYPE_BUILTIN;
}

CommandBarSuggestion SuggestionFromMatch(const AutocompleteMatch& match) {
  CommandBarSuggestion suggestion;
  suggestion.destination_url = match.destination_url.spec();
  suggestion.contents = base::UTF16ToUTF8(match.contents);
  suggestion.description = base::UTF16ToUTF8(match.description);
  suggestion.is_search = AutocompleteMatch::IsSearchType(match.type);
  suggestion.transition = static_cast<uint32_t>(match.transition);
  suggestion.has_post_content = !!match.post_content;
  suggestion.from_keyword = match.from_keyword;
  return suggestion;
}

std::vector<CommandBarSuggestion> SuggestionsFromResult(
    const AutocompleteResult& result) {
  std::vector<CommandBarSuggestion> suggestions;
  for (const AutocompleteMatch& match : result) {
    suggestions.push_back(SuggestionFromMatch(match));
  }
  return suggestions;
}

}  // namespace cloud_chrome::command_bar
