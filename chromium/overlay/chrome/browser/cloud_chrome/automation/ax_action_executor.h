// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_AX_ACTION_EXECUTOR_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_AX_ACTION_EXECUTOR_H_

#include <string>

#include "base/functional/callback.h"
#include "chrome/browser/cloud_chrome/automation/action_router.h"

namespace content {
class RenderFrameHost;
}  // namespace content

namespace cloud_chrome::automation {

// Executes semantic click/fill actions through Chromium's browser-owned AX
// action path. The resolver is responsible for returning the live primary
// frame for the already-authorized Space/page request; it must not resolve
// arbitrary renderer or browser targets.
class AxActionExecutor final {
 public:
  using FrameResolver =
      base::RepeatingCallback<content::RenderFrameHost*(
          const ActionRouter::Request&)>;

  explicit AxActionExecutor(FrameResolver frame_resolver);
  AxActionExecutor(const AxActionExecutor&) = delete;
  AxActionExecutor& operator=(const AxActionExecutor&) = delete;
  ~AxActionExecutor();

  // Performs page.click and page.fill using the authorized AX ref. Other
  // product methods remain owned by their corresponding executor backend.
  void Execute(ActionRouter::Action action,
               ActionRouter::CompletionCallback callback);

 private:
  static ActionRouter::Error ErrorFor(ActionRouter::ErrorCode code,
                                      std::string message);

  FrameResolver frame_resolver_;
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_AX_ACTION_EXECUTOR_H_
