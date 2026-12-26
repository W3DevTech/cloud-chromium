// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_history.h"

#include <algorithm>
#include <utility>

namespace cloud_chrome::cloud_tabs {

CloudTabHistory::CloudTabHistory() = default;
CloudTabHistory::~CloudTabHistory() = default;

// static
bool CloudTabHistory::CanShow(const GURL& url) {
  return url.SchemeIsHTTPOrHTTPS() && !url.has_username() &&
         !url.has_password();
}

int CloudTabHistory::Push(CloudEntry entry) {
  entries_.erase(entries_.upper_bound(current_), entries_.end());
  current_ = ++last_number_;
  entries_[current_] = std::move(entry);
  Trim(current_);
  return current_;
}

void CloudTabHistory::Adopt(int number, CloudEntry entry) {
  entries_[number] = std::move(entry);
  last_number_ = std::max(last_number_, number);
  if (!current_) {
    current_ = number;
  }
  Trim(number);
}

CloudTabHistory::Result CloudTabHistory::Apply(
    const std::vector<CloudEntry>& cloud,
    int index,
    bool may_move) {
  if (index < 0 || static_cast<size_t>(index) >= cloud.size() ||
      !entries_.contains(current_)) {
    return {};
  }
  const CloudEntry& now = cloud[index];
  if (!CanShow(now.url)) {
    return {};
  }
  CloudEntry& mine = entries_[current_];
  if (mine.id == now.id) {
    if (mine.url == now.url && mine.title == now.title) {
      return {};
    }
    mine = now;
    return {Change::kUpdate, current_};
  }
  // Replaced in the cloud (or not yet known): the same place in the tab.
  if (mine.id == 0 || std::ranges::none_of(cloud, [&](const CloudEntry& entry) {
        return entry.id == mine.id;
      })) {
    mine = now;
    return {Change::kUpdate, current_};
  }
  if (!may_move) {
    mine = now;
    return {Change::kUpdate, current_};
  }
  for (auto& [number, entry] : entries_) {
    if (entry.id == now.id) {
      entry = now;
      return {Change::kGoTo, number};
    }
  }
  return {Change::kPush, Push(now)};
}

void CloudTabHistory::Trim(int number) {
  for (auto it = entries_.begin();
       entries_.size() > kMaxKept && it != entries_.end();) {
    if (it->first == current_ || it->first == number) {
      ++it;
    } else {
      it = entries_.erase(it);
    }
  }
}

const CloudEntry* CloudTabHistory::Get(int number) const {
  auto it = entries_.find(number);
  return it == entries_.end() ? nullptr : &it->second;
}

const CloudEntry* CloudTabHistory::LastAtOrBefore(
    base::FunctionRef<bool(const GURL&)> keep) const {
  for (auto it = entries_.upper_bound(current_); it != entries_.begin();) {
    --it;
    if (keep(it->second.url)) {
      return &it->second;
    }
  }
  return nullptr;
}

void CloudTabHistory::SetCurrent(int number) {
  if (entries_.contains(number)) {
    current_ = number;
  }
}

void CloudTabHistory::Unbind() {
  if (entries_.contains(current_)) {
    entries_[current_].id = 0;
  }
}

}  // namespace cloud_chrome::cloud_tabs
