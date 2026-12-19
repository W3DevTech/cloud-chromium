// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_AUTOCOMPLETE_SUGGESTION_MAPPING_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_AUTOCOMPLETE_SUGGESTION_MAPPING_H_

#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestion_source.h"

struct AutocompleteMatch;
class AutocompleteResult;

namespace cloud_chrome::command_bar {

// The provider types the command bar's AutocompleteController is built with:
// history (quick and URL), bookmarks, shortcuts, search and the built-in pages.
// Nothing else is instantiated.
//
// Adding a type is a reviewed change with a stated data-egress and
// Space-boundary analysis, and must change the unit test that pins this mask.
// Deliberately absent (all of AutocompleteClassifier::DefaultOmniboxProviders()
// outside the mask): TYPE_CLIPBOARD (the OS clipboard is not a Space
// boundary), TYPE_OPEN_TAB (the bar lists open tabs itself), TYPE_KEYWORD,
// TYPE_FEATURED_SEARCH, TYPE_CONTEXTUAL_SEARCH, TYPE_ZERO_SUGGEST*,
// TYPE_DOCUMENT, TYPE_CROSS_DEVICE_TAB, TYPE_HISTORY_CLUSTER_PROVIDER,
// TYPE_HISTORY_EMBEDDINGS, TYPE_ENTERPRISE_SEARCH_AGGREGATOR,
// TYPE_VOICE_SUGGEST, TYPE_TAB_GROUP, TYPE_ON_DEVICE_HEAD, TYPE_HISTORY_FUZZY,
// TYPE_CALCULATOR, TYPE_VERBATIM_MATCH, TYPE_QUERY_TILE,
// TYPE_MOST_VISITED_SITES, TYPE_UNSCOPED_EXTENSION and TYPE_RECENTLY_CLOSED_TABS.
int AllowedAutocompleteProviderTypes();

// Reduces one match to plain data. Copies the destination, text, search-ness,
// page transition and the POST / keyword markers the model needs to drop such
// matches. It reads nothing else: in particular never `match.actions`, which
// would let a provider-client UI action run (those fall back to last-active
// window lookups that can cross the Space boundary). The model only ever sees
// URLs and search terms, so the bar has no way to run an action.
CommandBarSuggestion SuggestionFromMatch(const AutocompleteMatch& match);

std::vector<CommandBarSuggestion> SuggestionsFromResult(
    const AutocompleteResult& result);

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_AUTOCOMPLETE_SUGGESTION_MAPPING_H_
