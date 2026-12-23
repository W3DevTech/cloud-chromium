// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_INPUT_QUEUE_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_INPUT_QUEUE_H_

#include <stddef.h>

#include <deque>

#include "base/values.h"

namespace cloud_chrome::cloud_tabs {

// Input waiting for the request in flight. Moves and wheel turns that follow
// each other merge; clicks and keys never do.
class CloudTabInputQueue {
 public:
  // The worker takes at most this many in one request.
  static constexpr size_t kMaxBatch = 32;
  // Beyond this the connection is too slow for the input to still be wanted.
  static constexpr size_t kMaxQueued = 512;

  CloudTabInputQueue();
  ~CloudTabInputQueue();

  // An event as the worker reads it.
  void Push(base::DictValue event);
  // The next request's events. A key never shares a request with a click before
  // it: the worker's browser finds the clicked element first, and the key would
  // overtake it. A "copy" event is always alone; it is another command.
  base::ListValue Take();
  void Clear();
  bool empty() const { return events_.empty(); }

 private:
  std::deque<base::DictValue> events_;
};

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_INPUT_QUEUE_H_
