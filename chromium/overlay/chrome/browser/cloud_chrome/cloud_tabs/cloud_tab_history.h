// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_HISTORY_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_HISTORY_H_

#include <map>
#include <string>
#include <vector>

#include "base/functional/function_ref.h"
#include "url/gurl.h"

namespace cloud_chrome::cloud_tabs {

struct CloudEntry {
  // The worker's history entry ID; 0 while it is not known yet.
  int id = 0;
  GURL url;
  std::u16string title;
};

// Matches the tab's own history entries (numbered from 1, the fragment of the
// internal URL) with the cloud page's entries. The cloud is the truth.
class CloudTabHistory {
 public:
  // The entries that are kept, as many as a tab keeps of its own.
  static constexpr size_t kMaxKept = 50;

  enum class Change {
    kNone,
    kUpdate,  // The current entry has a new address or title.
    kPush,    // Add the entry `number` to the tab.
    kGoTo,    // The cloud moved by itself; show the entry `number`.
  };
  struct Result {
    Change change = Change::kNone;
    int number = 0;
  };

  // Only a website's address, without credentials, may reach the address bar.
  static bool CanShow(const GURL& url);

  CloudTabHistory();
  ~CloudTabHistory();

  // Adds an entry after the current one, dropping those ahead of it.
  int Push(CloudEntry entry);
  // Sets the entry of a tab entry that already exists, as after a restore.
  void Adopt(int number, CloudEntry entry);
  // Takes the cloud page's history and its current index. Without `may_move`
  // the current entry takes the address instead of a new or another one: each
  // move of the tab is a visit in the browser's history.
  Result Apply(const std::vector<CloudEntry>& cloud,
               int index,
               bool may_move = true);

  const CloudEntry* Get(int number) const;
  // The current entry, or the nearest before it, whose address `keep` takes.
  const CloudEntry* LastAtOrBefore(
      base::FunctionRef<bool(const GURL&)> keep) const;
  void SetCurrent(int number);
  // The current entry takes whatever the cloud shows next.
  void Unbind();
  int current() const { return current_; }

 private:
  // Drops the oldest entries, but never the current one or `number`.
  void Trim(int number);

  std::map<int, CloudEntry> entries_;
  int current_ = 0;
  int last_number_ = 0;
};

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_HISTORY_H_
