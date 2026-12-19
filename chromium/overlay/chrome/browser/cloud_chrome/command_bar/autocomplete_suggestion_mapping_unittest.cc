// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/autocomplete_suggestion_mapping.h"

#include <memory>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "components/omnibox/browser/actions/omnibox_action.h"
#include "components/omnibox/browser/actions/omnibox_action_concepts.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/omnibox/browser/autocomplete_match_type.h"
#include "components/omnibox/browser/autocomplete_provider.h"
#include "components/search_engines/template_url.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"

namespace cloud_chrome::command_bar {

// The provider allowlist is the Space-boundary and data-egress guarantee of the
// bar's suggestions: anything outside it (clipboard, other windows' tabs,
// cross-device tabs, zero suggest, document search) is never instantiated.
// This pins the exact mask, so adding a type fails here and forces the reviewed
// change the header asks for.
TEST(AutocompleteSuggestionMappingTest, ProviderTypesAreExactlyTheAllowlist) {
  using Type = AutocompleteProvider::Type;
  const int expected = static_cast<int>(
      Type::kHistoryQuick | Type::kHistoryUrl | Type::kBookmark |
      Type::kShortcuts | Type::kSearch | Type::kBuiltin);
  EXPECT_EQ(AllowedAutocompleteProviderTypes(), expected);
}

TEST(AutocompleteSuggestionMappingTest, NetworkClipboardAndCrossWindowProvidersAreExcluded) {
  const int allowed = AllowedAutocompleteProviderTypes();
  const struct {
    int type;
    const char* name;
  } kExcluded[] = {
      {static_cast<int>(AutocompleteProvider::Type::kClipboard), "CLIPBOARD"},
      {static_cast<int>(AutocompleteProvider::Type::kOpenTab), "OPEN_TAB"},
      {static_cast<int>(AutocompleteProvider::Type::kKeyword), "KEYWORD"},
      {static_cast<int>(AutocompleteProvider::Type::kFeaturedSearch), "FEATURED_SEARCH"},
      {static_cast<int>(AutocompleteProvider::Type::kContextualSearch), "CONTEXTUAL_SEARCH"},
      {static_cast<int>(AutocompleteProvider::Type::kZeroSuggest), "ZERO_SUGGEST"},
      {static_cast<int>(AutocompleteProvider::Type::kZeroSuggestLocalHistory),
       "ZERO_SUGGEST_LOCAL_HISTORY"},
      {static_cast<int>(AutocompleteProvider::Type::kDocument), "DOCUMENT"},
      {static_cast<int>(AutocompleteProvider::Type::kCrossDeviceTab), "CROSS_DEVICE_TAB"},
      {static_cast<int>(AutocompleteProvider::Type::kHistoryClusterProvider),
       "HISTORY_CLUSTER_PROVIDER"},
      {static_cast<int>(AutocompleteProvider::Type::kHistoryEmbeddings), "HISTORY_EMBEDDINGS"},
      {static_cast<int>(AutocompleteProvider::Type::kEnterpriseSearchAggregator),
       "ENTERPRISE_SEARCH_AGGREGATOR"},
      {static_cast<int>(AutocompleteProvider::Type::kVoiceSuggest), "VOICE_SUGGEST"},
      {static_cast<int>(AutocompleteProvider::Type::kTabGroup), "TAB_GROUP"},
      {static_cast<int>(AutocompleteProvider::Type::kOnDeviceHead), "ON_DEVICE_HEAD"},
      {static_cast<int>(AutocompleteProvider::Type::kHistoryFuzzy), "HISTORY_FUZZY"},
      {static_cast<int>(AutocompleteProvider::Type::kCalculator), "CALCULATOR"},
      {static_cast<int>(AutocompleteProvider::Type::kVerbatimMatch), "VERBATIM_MATCH"},
      {static_cast<int>(AutocompleteProvider::Type::kQueryTile), "QUERY_TILE"},
      {static_cast<int>(AutocompleteProvider::Type::kMostVisitedSites), "MOST_VISITED_SITES"},
      {static_cast<int>(AutocompleteProvider::Type::kUnscopedExtension), "UNSCOPED_EXTENSION"},
      {static_cast<int>(AutocompleteProvider::Type::kRecentlyClosedTabs),
       "RECENTLY_CLOSED_TABS"},
  };
  for (const auto& excluded : kExcluded) {
    EXPECT_EQ(allowed & excluded.type, 0) << excluded.name << " is allowed";
  }
}

TEST(AutocompleteSuggestionMappingTest, ANavigationMatchKeepsItsDestinationAndTransition) {
  AutocompleteMatch match;
  match.type = omnibox::AutocompleteMatchType::kHistoryUrl;
  match.destination_url = GURL("https://example.com/page");
  match.contents = u"example.com/page";
  match.description = u"Example Page";
  match.transition = ui::PAGE_TRANSITION_TYPED;

  const CommandBarSuggestion suggestion = SuggestionFromMatch(match);
  EXPECT_EQ(suggestion.destination_url, "https://example.com/page");
  EXPECT_EQ(suggestion.contents, "example.com/page");
  EXPECT_EQ(suggestion.description, "Example Page");
  EXPECT_FALSE(suggestion.is_search);
  EXPECT_EQ(suggestion.transition,
            static_cast<uint32_t>(ui::PAGE_TRANSITION_TYPED));
  EXPECT_FALSE(suggestion.has_post_content);
  EXPECT_FALSE(suggestion.from_keyword);
}

TEST(AutocompleteSuggestionMappingTest, ASearchMatchIsMarkedAsSearch) {
  AutocompleteMatch match;
  match.type = omnibox::AutocompleteMatchType::kSearchSuggest;
  match.destination_url = GURL("https://search.example/?q=kittens");
  match.contents = u"kittens";
  match.transition = ui::PAGE_TRANSITION_GENERATED;

  const CommandBarSuggestion suggestion = SuggestionFromMatch(match);
  EXPECT_TRUE(suggestion.is_search);
  EXPECT_EQ(suggestion.transition,
            static_cast<uint32_t>(ui::PAGE_TRANSITION_GENERATED));
}

// The model drops POST and keyword matches; the mapping must say so for it to.
TEST(AutocompleteSuggestionMappingTest, PostAndKeywordMarkersAreCarried) {
  AutocompleteMatch post;
  post.type = omnibox::AutocompleteMatchType::kSearchSuggest;
  post.destination_url = GURL("https://search.example/");
  post.post_content = std::make_unique<TemplateURLRef::PostContent>();
  EXPECT_TRUE(SuggestionFromMatch(post).has_post_content);

  AutocompleteMatch keyword;
  keyword.type = omnibox::AutocompleteMatchType::kSearchSuggest;
  keyword.destination_url = GURL("https://keyword.example/");
  keyword.from_keyword = true;
  EXPECT_TRUE(SuggestionFromMatch(keyword).from_keyword);
}

namespace {

// An action that records being run. The mapping must never run one.
class CountingAction : public OmniboxAction {
 public:
  explicit CountingAction(int* executed)
      : OmniboxAction(LabelStrings(u"", u"", u"", u""), GURL()),
        executed_(executed) {}

  void Execute(ExecutionContext& context) const override { ++*executed_; }
  OmniboxActionId ActionId() const override {
    return OmniboxActionId::UNKNOWN;
  }

 private:
  ~CountingAction() override = default;
  raw_ptr<int> executed_;
};

}  // namespace

// The bar forwards URLs and search terms only. A match that carries provider
// actions (sharing hub, clear browsing data, ...) maps to the same plain data
// as one that does not, and mapping never runs an action: those actions fall
// back to last-active-window lookups that can cross the Space boundary.
TEST(AutocompleteSuggestionMappingTest, ProviderActionsAreNeverRun) {
  int executed = 0;
  AutocompleteMatch plain;
  plain.type = omnibox::AutocompleteMatchType::kHistoryUrl;
  plain.destination_url = GURL("https://example.com/");
  plain.contents = u"example.com";

  AutocompleteMatch with_action = plain;
  with_action.actions.push_back(base::MakeRefCounted<CountingAction>(&executed));
  ASSERT_EQ(with_action.actions.size(), 1u);

  const CommandBarSuggestion a = SuggestionFromMatch(plain);
  const CommandBarSuggestion b = SuggestionFromMatch(with_action);
  EXPECT_EQ(executed, 0);
  EXPECT_EQ(a.destination_url, b.destination_url);
  EXPECT_EQ(a.contents, b.contents);
  EXPECT_EQ(a.description, b.description);
  EXPECT_EQ(a.is_search, b.is_search);
  EXPECT_EQ(a.transition, b.transition);
  EXPECT_EQ(a.has_post_content, b.has_post_content);
  EXPECT_EQ(a.from_keyword, b.from_keyword);
}

}  // namespace cloud_chrome::command_bar
