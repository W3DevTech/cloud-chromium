// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/machine_viewer_socket.h"

#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::machines {
namespace {

class FramePumpTest : public testing::Test {
 protected:
  void Show(std::vector<uint8_t> frame, base::OnceClosure shown) {
    frames_.push_back(frame[0]);
    shown_ = std::move(shown);
  }

  std::vector<int> frames_;
  base::OnceClosure shown_;
  FramePump pump_{base::BindRepeating(&FramePumpTest::Show,
                                      base::Unretained(this))};
};

TEST_F(FramePumpTest, OnlyTheNewestFrameWaits) {
  pump_.Push({1});
  pump_.Push({2});
  pump_.Push({3});
  EXPECT_EQ(frames_, std::vector<int>({1}));
  std::move(shown_).Run();
  EXPECT_EQ(frames_, std::vector<int>({1, 3}));
  std::move(shown_).Run();
  EXPECT_EQ(frames_, std::vector<int>({1, 3}));
  pump_.Push({4});
  EXPECT_EQ(frames_, std::vector<int>({1, 3, 4}));
}

TEST_F(FramePumpTest, ResetForgetsWhatIsWaitedFor) {
  pump_.Push({1});
  pump_.Push({2});
  base::OnceClosure old = std::move(shown_);
  pump_.Reset();
  pump_.Push({3});
  EXPECT_EQ(frames_, std::vector<int>({1, 3}));
  pump_.Push({4});
  // The first page's answer no longer counts.
  std::move(old).Run();
  EXPECT_EQ(frames_, std::vector<int>({1, 3}));
  std::move(shown_).Run();
  EXPECT_EQ(frames_, std::vector<int>({1, 3, 4}));
}

}  // namespace
}  // namespace cloud_chrome::machines
