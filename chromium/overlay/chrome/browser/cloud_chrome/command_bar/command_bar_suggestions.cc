// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestions.h"

#include <algorithm>
#include <array>
#include <set>
#include <utility>

#include "base/strings/string_util.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"
#include "url/gurl.h"

namespace cloud_chrome::command_bar {

bool IsAllowedSuggestionUrl(std::string_view url) {
  const GURL gurl(url);
  return gurl.is_valid() && gurl.SchemeIsHTTPOrHTTPS() && gurl.has_host() &&
         !gurl.has_username() && !gurl.has_password();
}

namespace {

// chrome:// hosts the bar opens when the person types them. Deliberately
// short; anything not listed (crash, kill, hang, gpucrash, quit, restart,
// inducebrowsercrashforrealz, dino, net-internals, inspect, ...) goes to
// search like any other text.
constexpr auto kTypedInternalHosts = std::to_array<std::string_view>({
    "about",
    "bookmarks",
    "cloud-chrome-status",
    "downloads",
    "extensions",
    "flags",
    "history",
    "newtab",
    "settings",
    "version",
});

}  // namespace

bool IsAllowedTypedInternalUrl(std::string_view url) {
  const GURL gurl(url);
  return gurl.is_valid() && gurl.SchemeIs("chrome") && gurl.has_host() &&
         !gurl.has_username() && !gurl.has_password() && !gurl.has_port() &&
         std::ranges::contains(kTypedInternalHosts, gurl.host());
}

bool IsWhatWasTyped(std::string_view destination, std::string_view typed_text) {
  const std::string_view typed =
      base::TrimWhitespaceASCII(typed_text, base::TRIM_ALL);
  if (typed.empty() || destination.empty()) {
    return false;
  }
  for (const char c : typed) {
    // Plain printable ASCII only: no control characters (GURL drops tabs and
    // new lines inside a URL) and nothing a normalization could rewrite into
    // a different host.
    if (static_cast<unsigned char>(c) < 0x20 ||
        static_cast<unsigned char>(c) > 0x7e) {
      return false;
    }
  }
  // The address itself is written out: "chrome://" and a plain host name. User
  // info, a port, a trailing dot, percent escapes, back slashes and the like
  // are refused even when URL canonicalization would drop them and land on an
  // allowlisted page.
  constexpr std::string_view kPrefix = "chrome://";
  if (!base::StartsWith(typed, kPrefix, base::CompareCase::INSENSITIVE_ASCII) ||
      typed.find('\\') != std::string_view::npos) {
    return false;
  }
  const std::string_view rest = typed.substr(kPrefix.size());
  const std::string_view authority = rest.substr(0, rest.find_first_of("/?#"));
  if (authority.empty()) {
    return false;
  }
  for (const char c : authority) {
    if (!base::IsAsciiAlpha(c) && !base::IsAsciiDigit(c) && c != '-') {
      return false;
    }
  }
  const GURL typed_url(typed);
  const GURL dest(destination);
  return typed_url.is_valid() && dest.is_valid() &&
         typed_url.spec() == dest.spec();
}

bool IsAllowedTypedInternalDestination(std::string_view destination,
                                       std::string_view typed_text) {
  return IsAllowedTypedInternalUrl(destination) &&
         IsWhatWasTyped(destination, typed_text);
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

  // An exact address needs a fresh-tab action even if autocomplete drops
  // duplicates. Never construct this action from a title or a partial match.
  const GURL typed(context.typed_text);
  std::vector<CommandBarSuggestion> candidates;
  if (IsAllowedSuggestionUrl(context.typed_text) && seen.contains(typed)) {
    seen.erase(typed);
    CommandBarSuggestion fresh;
    fresh.destination_url = typed.spec();
    fresh.description = "Open in a new tab";
    candidates.push_back(std::move(fresh));
  }
  candidates.insert(candidates.end(), suggestions.begin(), suggestions.end());
  for (const CommandBarSuggestion& suggestion : candidates) {
    if (rows.size() >= kMaxSuggestionRows) {
      break;
    }
    // A POST-backed match cannot be reopened as a plain URL, and keyword mode
    // is not supported by the bar.
    if (suggestion.has_post_content || suggestion.from_keyword) {
      continue;
    }
    // http(s) always; a chrome:// page only when it is on the allowlist and
    // exactly what the person typed (never a completion or a search).
    const bool typed_destination =
        !suggestion.is_search &&
        IsAllowedTypedInternalDestination(suggestion.destination_url,
                                          context.typed_text);
    if (!typed_destination &&
        !IsAllowedSuggestionUrl(suggestion.destination_url)) {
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
    row.typed_destination = typed_destination;
    row.transition = suggestion.transition;
    rows.push_back(std::move(row));
  }
  return rows;
}

}  // namespace cloud_chrome::command_bar
