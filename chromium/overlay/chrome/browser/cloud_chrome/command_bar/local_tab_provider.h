// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_LOCAL_TAB_PROVIDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_LOCAL_TAB_PROVIDER_H_

#include <cstddef>
#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_provider.h"

namespace cloud_chrome::command_bar {

// Open tabs of the CURRENT Space ("Switch to Tab"). Needs no lease and no
// sign-in, and reads no history. Even in kAllSpaces scope this provider only
// returns the current Space's tabs until the all-Spaces step exists.
class LocalTabProvider : public CommandBarProvider {
 public:
  // Bounds the snapshot that crosses the WebUI boundary.
  static constexpr size_t kMaxRows = 100;

  std::vector<CommandBarRow> Provide(
      const CommandBarProviderContext& context) const override;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_LOCAL_TAB_PROVIDER_H_
