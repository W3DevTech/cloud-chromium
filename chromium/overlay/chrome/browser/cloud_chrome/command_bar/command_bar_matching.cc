// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_matching.h"

#include <utility>

#include "base/strings/string_split.h"
#include "base/strings/string_util.h"

namespace cloud_chrome::command_bar {

CommandBarQuery::CommandBarQuery(std::string_view text) {
  normalized_ = base::ToLowerASCII(text);
  terms_ = base::SplitString(normalized_, base::kWhitespaceASCII,
                             base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  // Normalize whitespace so a multi-word prefix match is not defeated by
  // doubled spaces.
  normalized_ = base::JoinString(terms_, " ");
}

CommandBarQuery::~CommandBarQuery() = default;

std::optional<int> CommandBarQuery::Score(std::string_view primary,
                                          std::string_view secondary) const {
  if (terms_.empty()) {
    return 0;
  }
  const std::string lower_primary = base::ToLowerASCII(primary);
  const std::string lower_secondary = base::ToLowerASCII(secondary);

  bool all_in_primary = true;
  for (const std::string& term : terms_) {
    if (lower_primary.find(term) == std::string::npos) {
      all_in_primary = false;
      if (lower_secondary.find(term) == std::string::npos) {
        return std::nullopt;
      }
    }
  }
  if (all_in_primary) {
    return lower_primary.starts_with(normalized_) ? 0 : 1;
  }
  return 2;
}

}  // namespace cloud_chrome::command_bar
