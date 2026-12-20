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

// True for a chrome:// page that is safe to open because the person typed its
// address: the scheme is chrome, the host is on a short allowlist of ordinary
// pages (settings, history, downloads, bookmarks, extensions, version, flags,
// about, newtab and the Cloud Chromium status page), and the URL carries no
// credentials and no port. Everything else is refused: the debug and crash
// pages (crash, kill, hang, gpucrash, inducebrowsercrashforrealz, quit,
// restart, ...), chrome-untrusted:, javascript:, view-source:, file:, data:,
// hosts with a trailing dot and look-alike spellings.
bool IsAllowedTypedInternalUrl(std::string_view url);

// True when `destination` is exactly the address the person typed in
// `typed_text` (surrounding white space ignored): the typed text is plain
// ASCII without control characters, parses as a URL, and its canonical form
// equals `destination`. A completion or suggestion of something the person
// did not type never matches.
bool IsWhatWasTyped(std::string_view destination, std::string_view typed_text);

// The one rule that lets a chrome:// destination through: it must be on the
// allowlist and equal to what the person typed. Used when a row is built
// and again when it runs.
bool IsAllowedTypedInternalDestination(std::string_view destination,
                                       std::string_view typed_text);

// Upper bound on suggestion rows in one snapshot.
inline constexpr size_t kMaxSuggestionRows = 6;

// Turns raw suggestions into rows. Drops, never offers:
//  - destinations that fail IsAllowedSuggestionUrl, except an allowlisted
//    chrome:// page that is exactly what the person typed
//    (IsAllowedTypedInternalDestination; such a row has `typed_destination`),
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
