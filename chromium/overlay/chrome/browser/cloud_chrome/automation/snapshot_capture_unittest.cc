// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/snapshot_capture.h"

#include <utility>

#include "base/test/test_future.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/skia/include/core/SkBitmap.h"

namespace cloud_chrome::automation {

namespace {

SkBitmap MakeBitmap() {
  SkBitmap bitmap;
  bitmap.allocN32Pixels(3, 2);
  return bitmap;
}

TEST(SnapshotCaptureTest, ConvertsNonEmptyBitmap) {
  content::CopyFromSurfaceResult platform_result =
      viz::CopyOutputBitmapWithMetadata(MakeBitmap());

  SnapshotCapture::Result result =
      SnapshotCapture::ConvertForTesting(platform_result);

  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->width(), 3);
  EXPECT_EQ(result->height(), 2);
}

TEST(SnapshotCaptureTest, ReportsPlatformAndEmptyBitmapFailures) {
  content::CopyFromSurfaceResult platform_failure =
      base::unexpected(content::CopyFromSurfaceError::kTimeout);
  SnapshotCapture::Result failed =
      SnapshotCapture::ConvertForTesting(platform_failure);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code,
            SnapshotCapture::ErrorCode::kCaptureFailed);
  EXPECT_EQ(failed.error().platform_error,
            content::CopyFromSurfaceError::kTimeout);

  content::CopyFromSurfaceResult empty_bitmap =
      viz::CopyOutputBitmapWithMetadata(SkBitmap());
  SnapshotCapture::Result empty =
      SnapshotCapture::ConvertForTesting(empty_bitmap);
  ASSERT_FALSE(empty.has_value());
  EXPECT_EQ(empty.error().code, SnapshotCapture::ErrorCode::kEmptyBitmap);
}

TEST(SnapshotCaptureTest, RejectsUnboundedRequestsBeforeWebContentsCall) {
  SnapshotCapture capture;

  // gfx::Rect clamps negative sizes to 0, so a negative source rect cannot be
  // built here; the source-rect check in Capture() stays as a guard.

  base::test::TestFuture<SnapshotCapture::Result> invalid_size;
  capture.Capture(nullptr, gfx::Rect(), gfx::Size(8192, 2049),
                  base::Seconds(1), invalid_size.GetCallback());
  ASSERT_TRUE(invalid_size.IsReady());
  EXPECT_EQ(invalid_size.Take().error().code,
            SnapshotCapture::ErrorCode::kInvalidOutputSize);

  base::test::TestFuture<SnapshotCapture::Result> invalid_timeout;
  capture.Capture(nullptr, gfx::Rect(), gfx::Size(100, 100), base::Seconds(31),
                  invalid_timeout.GetCallback());
  ASSERT_TRUE(invalid_timeout.IsReady());
  EXPECT_EQ(invalid_timeout.Take().error().code,
            SnapshotCapture::ErrorCode::kInvalidTimeout);

  base::test::TestFuture<SnapshotCapture::Result> null_contents;
  capture.Capture(nullptr, gfx::Rect(), gfx::Size(100, 100), base::Seconds(1),
                  null_contents.GetCallback());
  ASSERT_TRUE(null_contents.IsReady());
  EXPECT_EQ(null_contents.Take().error().code,
            SnapshotCapture::ErrorCode::kNullWebContents);
}

}  // namespace

}  // namespace cloud_chrome::automation
