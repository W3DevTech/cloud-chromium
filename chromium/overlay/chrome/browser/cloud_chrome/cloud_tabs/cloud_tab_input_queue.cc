// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_input_queue.h"

#include <algorithm>
#include <string>
#include <utility>

namespace cloud_chrome::cloud_tabs {
namespace {

bool Is(const base::DictValue& event, const char* key, const char* value) {
  const std::string* found = event.FindString(key);
  return found && *found == value;
}

bool SameHeld(const base::DictValue& a, const base::DictValue& b) {
  return a.FindInt("buttons") == b.FindInt("buttons") &&
         a.FindInt("modifiers") == b.FindInt("modifiers");
}

bool IsClick(const base::DictValue& event) {
  return Is(event, "type", "mouse") && !Is(event, "action", "move");
}

}  // namespace

CloudTabInputQueue::CloudTabInputQueue() = default;
CloudTabInputQueue::~CloudTabInputQueue() = default;

void CloudTabInputQueue::Push(base::DictValue event) {
  if (!events_.empty()) {
    base::DictValue& last = events_.back();
    if (Is(event, "type", "mouse") && Is(event, "action", "move") &&
        Is(last, "type", "mouse") && Is(last, "action", "move") &&
        SameHeld(last, event)) {
      last = std::move(event);
      return;
    }
    if (Is(event, "type", "wheel") && Is(last, "type", "wheel") &&
        SameHeld(last, event)) {
      for (const char* key : {"deltaX", "deltaY"}) {
        event.Set(key, std::clamp(event.FindDouble(key).value_or(0) +
                                      last.FindDouble(key).value_or(0),
                                  -10000.0, 10000.0));
      }
      last = std::move(event);
      return;
    }
  }
  if (events_.size() >= kMaxQueued) {
    events_.clear();
    events_.push_back(base::DictValue().Set("type", "release"));
  }
  events_.push_back(std::move(event));
}

base::ListValue CloudTabInputQueue::Take() {
  base::ListValue batch;
  bool clicked = false;
  while (!events_.empty() && batch.size() < kMaxBatch) {
    base::DictValue& next = events_.front();
    const bool copy = Is(next, "type", "copy");
    if (!batch.empty() &&
        (copy ||
         (clicked && (Is(next, "type", "key") || Is(next, "type", "text"))))) {
      break;
    }
    clicked |= IsClick(next);
    batch.Append(std::move(next));
    events_.pop_front();
    if (copy) {
      break;
    }
  }
  return batch;
}

void CloudTabInputQueue::Clear() {
  events_.clear();
}

}  // namespace cloud_chrome::cloud_tabs
