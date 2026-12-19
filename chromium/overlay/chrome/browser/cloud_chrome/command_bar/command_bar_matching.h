// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_MATCHING_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_MATCHING_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cloud_chrome::command_bar {

// A user query split into lowercase whitespace-separated terms. Matching is a
// plain case-insensitive substring match over caller-supplied text; it reads
// no history. Case folding is ASCII-only: non-ASCII letters match only
// exactly. That is a known limit of this prototype.
class CommandBarQuery {
 public:
  explicit CommandBarQuery(std::string_view text);
  ~CommandBarQuery();

  bool empty() const { return terms_.empty(); }

  // Lower is better. nullopt when any term is missing from `primary` and
  // `secondary` combined.
  //  0: empty query, or `primary` starts with the whole query.
  //  1: every term occurs in `primary`.
  //  2: every term occurs in `primary` or `secondary`.
  std::optional<int> Score(std::string_view primary,
                           std::string_view secondary) const;

 private:
  std::string normalized_;
  std::vector<std::string> terms_;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_MATCHING_H_
