// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_CLOUD_TAB_PROVIDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_CLOUD_TAB_PROVIDER_H_

#include <cstddef>
#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_provider.h"

namespace cloud_chrome::command_bar {

// Read-only rows for the tabs of cloud Spaces, plus explanatory status rows.
// It only formats and fences what a CloudTabSource returned; it reads no
// network, session or history.
//
// Rules, each pinned by a test:
//  - Scope. In kCurrentSpace (the only scope reachable in this build) no other
//    Space's tabs, name or state are produced. The window's own product Space
//    never yields tab rows in any scope: its pages.list is served from the
//    same local tabs, which already have kOpenTab rows. For a paired Space it
//    can still yield a status row.
//  - Unpaired Space, default scope: nothing at all.
//  - Fencing. A listing for the window's own Space whose requested runtime
//    generation differs from the binding's yields one RUNTIME_REPLACED status
//    row and no tabs. Tabs whose Space id or runtime generation differ from
//    their listing, and closed tabs, are dropped. A previous generation's
//    titles are never shown.
//  - Distinct states. A stopped or failed runtime yields a status row and no
//    tab rows. For a tab whose runtime is up, an expired viewer and a
//    reconnecting viewer are separate disabled reasons, and a row is also
//    disabled when no activation path to the viewer exists. Precedence among
//    the tab reasons: expired, reconnecting, then no activation path.
//  - Rows carry location kCloud, never a favicon URL (a local favicon lookup
//    would send a cloud tab's URL to a favicon service), and the Space name
//    plus URL in the subtitle.
class CloudTabProvider : public CommandBarProvider {
 public:
  // Bounds the snapshot that crosses the WebUI boundary.
  static constexpr size_t kMaxRows = 50;

  std::vector<CommandBarRow> Provide(
      const CommandBarProviderContext& context) const override;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_CLOUD_TAB_PROVIDER_H_
