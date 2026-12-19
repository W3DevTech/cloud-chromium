// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_MOVE_TAB_PROVIDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_MOVE_TAB_PROVIDER_H_

#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_provider.h"

namespace cloud_chrome::command_bar {

// Rows for "Move this tab to a Cloud Space".
//  - Normal mode (stage kNone): one entry row, only when a Move source exists
//    and the Space is paired. It is disabled, with a stable reason, when Move
//    cannot run (MOVE_UNAVAILABLE), the active tab is not a movable http(s)
//    page (MOVE_NO_ELIGIBLE_TAB) or the strong lease check fails
//    (AGENT_OWNS_SPACE, RUNTIME_REPLACED, LEASE_EXPIRED).
//  - Picker (stage kPicking): an explanation row that says page state is not
//    moved and a login may be required, one row per Cloud Space the source
//    listed (disabled with a reason when the user cannot move into it), a
//    listing status row when there are none to show, and Back.
//  - Running (stage kRunning): the same explanation, one progress row for the
//    current state (creating, connecting, opening, ready, failed, uncertain or
//    cancelled) that says whether the tab in this Space is still open, and
//    only the controls that apply (Cancel, Retry, Back).
// It lists only Spaces the source returned, and never another Space's tabs.
class MoveTabProvider : public CommandBarProvider {
 public:
  std::vector<CommandBarRow> Provide(
      const CommandBarProviderContext& context) const override;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_MOVE_TAB_PROVIDER_H_
