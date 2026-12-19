// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_SPACE_ACTION_PROVIDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_SPACE_ACTION_PROVIDER_H_

#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_provider.h"

namespace cloud_chrome::command_bar {

// Space actions for the current window:
//  - New local Space (only when the environment can create one).
//  - Switch to Space, one row per OTHER Space the sidebar lists. Rows carry
//    the display name only: no tabs and no lease state of that Space.
//  - Take over / hand back for the CURRENT Space, only when it is paired. In
//    this build the row is always disabled (TAKEOVER_UNAVAILABLE) because no
//    native control transport exists; it is never faked.
//  - Sign in, disabled (SIGN_IN_UNAVAILABLE) because the bar has no native
//    sign-in entry point; it is never faked.
class SpaceActionProvider : public CommandBarProvider {
 public:
  std::vector<CommandBarRow> Provide(
      const CommandBarProviderContext& context) const override;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_SPACE_ACTION_PROVIDER_H_
