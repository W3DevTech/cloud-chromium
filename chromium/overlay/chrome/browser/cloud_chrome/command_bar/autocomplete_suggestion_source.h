// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_AUTOCOMPLETE_SUGGESTION_SOURCE_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_AUTOCOMPLETE_SUGGESTION_SOURCE_H_

#include <memory>
#include <string_view>

#include "base/memory/raw_ptr.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestion_source.h"
#include "components/omnibox/browser/autocomplete_controller.h"

class Profile;

namespace cloud_chrome::command_bar {

// URL and search suggestions from Chromium's own AutocompleteController, run
// without an omnibox view, popup or searchbox handler.
//
// The controller is built the way chrome://omnibox builds its debug
// controller: a ChromeAutocompleteProviderClient for `profile`, observed
// directly and not registered with the profile's AutocompleteControllerEmitter.
// It belongs to the window's own profile (a Space is its own profile), so it
// reads that Space's history, bookmarks and shortcuts and no other Space's.
//
// Only an explicit allowlist of providers is instantiated (see
// AllowedAutocompleteProviderTypes() in autocomplete_suggestion_mapping.h,
// where a unit test pins it). Clipboard, open tabs (the bar lists its
// own), keywords, zero suggest, documents, cross-device tabs and the other
// network or cross-window providers are excluded by name. TYPE_SEARCH is the
// one provider that sends the typed text to the profile's default search
// engine, as the stock omnibox does; that is a product decision tracked as an
// open item.
//
// The source only reports matches. It never reads or runs `match.actions` and
// never calls a provider-client UI method; the one-argument provider client
// falls back to last-active-window lookups for those, which would cross the
// Space boundary.
class AutocompleteSuggestionSource : public CommandBarSuggestionSource,
                                     public AutocompleteController::Observer {
 public:
  explicit AutocompleteSuggestionSource(Profile* profile);
  AutocompleteSuggestionSource(const AutocompleteSuggestionSource&) = delete;
  AutocompleteSuggestionSource& operator=(const AutocompleteSuggestionSource&) =
      delete;
  ~AutocompleteSuggestionSource() override;

  // CommandBarSuggestionSource:
  void Start(std::string_view text, ResultsCallback callback) override;
  void Stop() override;

  // AutocompleteController::Observer:
  void OnResultChanged(AutocompleteController* controller,
                       bool default_match_changed) override;

 private:
  raw_ptr<Profile> profile_;
  std::unique_ptr<AutocompleteController> controller_;
  ResultsCallback callback_;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_AUTOCOMPLETE_SUGGESTION_SOURCE_H_
