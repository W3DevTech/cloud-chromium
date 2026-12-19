// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_SNAPSHOT_CAPTURE_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_SNAPSHOT_CAPTURE_H_

#include <cstdint>
#include <string>

#include "base/functional/callback.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/render_widget_host_view.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"

namespace content {
class WebContents;
}  // namespace content

namespace cloud_chrome::automation {

// Performs one bounded CopyFromSurface request. Continuous frame capture is a
// separate remote-surface concern and is intentionally not part of this API.
class SnapshotCapture final {
 public:
  static constexpr int32_t kMaxOutputDimension = 8192;
  static constexpr int64_t kMaxOutputPixels = 16 * 1024 * 1024;

  enum class ErrorCode {
    kInvalidSourceRect,
    kInvalidOutputSize,
    kInvalidTimeout,
    kNullWebContents,
    kNullView,
    kSurfaceUnavailable,
    kCaptureFailed,
    kEmptyBitmap,
  };

  struct Error {
    ErrorCode code;
    content::CopyFromSurfaceError platform_error =
        content::CopyFromSurfaceError::kUnknown;
    std::string message;
  };

  using Result = base::expected<SkBitmap, Error>;
  using Callback = base::OnceCallback<void(Result)>;

  SnapshotCapture() = default;
  SnapshotCapture(const SnapshotCapture&) = delete;
  SnapshotCapture& operator=(const SnapshotCapture&) = delete;
  ~SnapshotCapture() = default;

  // An empty source rectangle asks Chromium to copy the complete surface.
  // Output dimensions and timeout are bounded before WebContents is touched.
  void Capture(content::WebContents* web_contents,
               const gfx::Rect& source_rect,
               const gfx::Size& output_size,
               base::TimeDelta timeout,
               Callback callback);

  // Translates a platform result without requiring a live RenderWidgetHostView
  // and is used by deterministic unit tests.
  static Result ConvertForTesting(
      const content::CopyFromSurfaceResult& platform_result);

 private:
  static void OnCaptured(Callback callback,
                         const content::CopyFromSurfaceResult& result);
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_SNAPSHOT_CAPTURE_H_
