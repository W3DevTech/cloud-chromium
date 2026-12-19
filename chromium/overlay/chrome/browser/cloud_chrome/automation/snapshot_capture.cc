// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/snapshot_capture.h"

#include <utility>

#include "base/functional/bind.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/render_widget_host_view.h"
#include "third_party/skia/include/core/SkBitmap.h"

namespace cloud_chrome::automation {

namespace {

SnapshotCapture::Error InvalidSourceRectError() {
  return {.code = SnapshotCapture::ErrorCode::kInvalidSourceRect,
          .message = "one-off capture source rectangle must be empty or sized"};
}

SnapshotCapture::Error InvalidOutputSizeError() {
  return {.code = SnapshotCapture::ErrorCode::kInvalidOutputSize,
          .message = "one-off capture output size exceeds bounded limits"};
}

SnapshotCapture::Error InvalidTimeoutError() {
  return {.code = SnapshotCapture::ErrorCode::kInvalidTimeout,
          .message = "one-off capture timeout must be between 1ms and 30s"};
}

}  // namespace

void SnapshotCapture::Capture(content::WebContents* web_contents,
                              const gfx::Rect& source_rect,
                              const gfx::Size& output_size,
                              base::TimeDelta timeout,
                              Callback callback) {
  if (source_rect.width() < 0 || source_rect.height() < 0) {
    std::move(callback).Run(base::unexpected(InvalidSourceRectError()));
    return;
  }

  const int64_t output_pixels =
      static_cast<int64_t>(output_size.width()) * output_size.height();
  if (output_size.width() <= 0 || output_size.height() <= 0 ||
      output_size.width() > kMaxOutputDimension ||
      output_size.height() > kMaxOutputDimension ||
      output_pixels > kMaxOutputPixels) {
    std::move(callback).Run(base::unexpected(InvalidOutputSizeError()));
    return;
  }

  if (timeout < base::Milliseconds(1) || timeout > base::Seconds(30)) {
    std::move(callback).Run(base::unexpected(InvalidTimeoutError()));
    return;
  }
  if (!web_contents) {
    std::move(callback).Run(
        base::unexpected(Error{.code = ErrorCode::kNullWebContents,
                               .message =
                                   "one-off capture requires WebContents"}));
    return;
  }

  content::RenderWidgetHostView* view =
      web_contents->GetRenderWidgetHostView();
  if (!view) {
    std::move(callback).Run(
        base::unexpected(Error{.code = ErrorCode::kNullView,
                               .message = "WebContents has no render view"}));
    return;
  }
  if (!view->IsSurfaceAvailableForCopy()) {
    std::move(callback).Run(base::unexpected(
        Error{.code = ErrorCode::kSurfaceUnavailable,
              .message = "render surface is unavailable for one-off capture"}));
    return;
  }

  view->CopyFromSurface(
      source_rect, output_size, timeout,
      base::BindOnce(&SnapshotCapture::OnCaptured, std::move(callback)));
}

// static
SnapshotCapture::Result SnapshotCapture::ConvertForTesting(
    const content::CopyFromSurfaceResult& platform_result) {
  if (!platform_result.has_value()) {
    return base::unexpected(
        Error{.code = ErrorCode::kCaptureFailed,
              .platform_error = platform_result.error(),
              .message = "CopyFromSurface returned an error"});
  }
  if (platform_result->bitmap.drawsNothing()) {
    return base::unexpected(
        Error{.code = ErrorCode::kEmptyBitmap,
              .message = "CopyFromSurface returned an empty bitmap"});
  }
  return platform_result->bitmap;
}

// static
void SnapshotCapture::OnCaptured(
    Callback callback,
    const content::CopyFromSurfaceResult& result) {
  std::move(callback).Run(ConvertForTesting(result));
}

}  // namespace cloud_chrome::automation
