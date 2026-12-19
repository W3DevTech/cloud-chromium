// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_REMOTE_WORKER_ORIGIN_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_REMOTE_WORKER_ORIGIN_H_

#include <optional>
#include <string>
#include <string_view>

namespace cloud_chrome::remote {

struct WorkerOrigin {
  std::string https;
  std::string wss;
};

std::optional<WorkerOrigin> ParseWorkerOrigin(std::string_view configured);

}  // namespace cloud_chrome::remote

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_REMOTE_WORKER_ORIGIN_H_
