// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_input_queue.h"

#include <utility>

#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::cloud_tabs {
namespace {

base::DictValue Mouse(const char* action, double x, int buttons = 0) {
  return base::DictValue()
      .Set("type", "mouse")
      .Set("action", action)
      .Set("x", x)
      .Set("buttons", buttons);
}

TEST(CloudTabInputQueueTest, MergesMovesAndWheelsButNeverClicksOrKeys) {
  CloudTabInputQueue queue;
  queue.Push(Mouse("move", 0.1));
  queue.Push(Mouse("move", 0.2));
  queue.Push(Mouse("down", 0.2, 1));
  queue.Push(Mouse("down", 0.2, 1));
  queue.Push(Mouse("move", 0.3, 1));
  queue.Push(base::DictValue().Set("type", "wheel").Set("deltaY", 9000.0));
  queue.Push(base::DictValue().Set("type", "wheel").Set("deltaY", 9000.0));
  queue.Push(base::DictValue().Set("type", "key"));
  queue.Push(base::DictValue().Set("type", "key"));
  base::ListValue batch = queue.Take();
  ASSERT_EQ(5u, batch.size());
  EXPECT_EQ(0.2, batch[0].GetDict().FindDouble("x"));
  EXPECT_EQ(10000.0, batch[4].GetDict().FindDouble("deltaY"));
  // The keys wait until the clicks have been applied.
  EXPECT_EQ(2u, queue.Take().size());
  EXPECT_TRUE(queue.empty());
}

TEST(CloudTabInputQueueTest, ACopyKeepsItsPlaceAndIsAlone) {
  CloudTabInputQueue queue;
  queue.Push(base::DictValue().Set("type", "key"));
  queue.Push(base::DictValue().Set("type", "copy"));
  queue.Push(base::DictValue().Set("type", "key"));
  EXPECT_EQ(1u, queue.Take().size());
  base::ListValue copy = queue.Take();
  ASSERT_EQ(1u, copy.size());
  EXPECT_EQ("copy", *copy[0].GetDict().FindString("type"));
  EXPECT_EQ(1u, queue.Take().size());
  EXPECT_TRUE(queue.empty());
}

TEST(CloudTabInputQueueTest, BatchesAreBounded) {
  CloudTabInputQueue queue;
  for (int i = 0; i < 40; ++i) {
    queue.Push(base::DictValue().Set("type", "key"));
  }
  EXPECT_EQ(CloudTabInputQueue::kMaxBatch, queue.Take().size());
  EXPECT_EQ(8u, queue.Take().size());
  EXPECT_TRUE(queue.empty());
}

}  // namespace
}  // namespace cloud_chrome::cloud_tabs
