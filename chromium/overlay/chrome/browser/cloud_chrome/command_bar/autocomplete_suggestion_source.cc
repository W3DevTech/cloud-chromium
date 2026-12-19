// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/autocomplete_suggestion_source.h"

#include <utility>
#include <vector>

#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/cloud_chrome/command_bar/autocomplete_suggestion_mapping.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_provider_client.h"
#include "chrome/browser/autocomplete/chrome_autocomplete_scheme_classifier.h"
#include "chrome/browser/profiles/profile.h"
#include "components/omnibox/browser/autocomplete_controller_config.h"
#include "components/omnibox/browser/autocomplete_enums.h"
#include "components/omnibox/browser/autocomplete_input.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "components/omnibox/browser/autocomplete_provider.h"
#include "components/omnibox/browser/autocomplete_result.h"
#include "third_party/metrics_proto/omnibox_event.pb.h"
#include "third_party/metrics_proto/omnibox_focus_type.pb.h"

namespace cloud_chrome::command_bar {

AutocompleteSuggestionSource::AutocompleteSuggestionSource(Profile* profile)
    : profile_(profile) {
  controller_ = std::make_unique<AutocompleteController>(
      std::make_unique<ChromeAutocompleteProviderClient>(profile_),
      AutocompleteControllerConfig{
          .provider_types = AllowedAutocompleteProviderTypes(),
          .show_iph_matches = false});
  // Observed directly; no reason to hook it up to the profile-keyed
  // AutocompleteControllerEmitter.
  controller_->AddObserver(this);
}

AutocompleteSuggestionSource::~AutocompleteSuggestionSource() {
  callback_.Reset();
  controller_->RemoveObserver(this);
}

void AutocompleteSuggestionSource::Start(std::string_view text,
                                         ResultsCallback callback) {
  callback_ = std::move(callback);
  const std::u16string input_text = base::UTF8ToUTF16(text);
  AutocompleteInput input(input_text, input_text.length(),
                          metrics::OmniboxEventProto::OTHER,
                          ChromeAutocompleteSchemeClassifier(profile_));
  input.set_prevent_inline_autocomplete(true);
  input.set_focus_type(metrics::OmniboxFocusType::INTERACTION_DEFAULT);
  // OnResultChanged runs from inside Start() at least once.
  controller_->Start(input);
}

void AutocompleteSuggestionSource::Stop() {
  // Drop the callback first: stopping with kClobbered clears results and may
  // notify, and nothing may be delivered after Stop().
  callback_.Reset();
  controller_->Stop(AutocompleteStopReason::kClobbered);
}

void AutocompleteSuggestionSource::OnResultChanged(
    AutocompleteController* controller,
    bool default_match_changed) {
  if (controller != controller_.get() || !callback_) {
    return;
  }
  std::vector<CommandBarSuggestion> suggestions =
      SuggestionsFromResult(controller->result());
  // Copy: the service may Stop() this source from inside the callback.
  ResultsCallback callback = callback_;
  callback.Run(std::move(suggestions));
}

}  // namespace cloud_chrome::command_bar
