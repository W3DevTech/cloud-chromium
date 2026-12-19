// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_REMOTE_DEVICE_TAB_PROVIDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_REMOTE_DEVICE_TAB_PROVIDER_H_

#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_provider.h"

namespace cloud_chrome::command_bar {

// The "Other devices" section: the open tabs of the account's other devices
// (design 04-account-sync, section D). Each tab gets "Open here" (kRemoteTab)
// and, when the window's Space can move a tab to a Cloud Space,
// "Move to Cloud Space" (kRemoteTabMove) right after it.
//
// Rows carry the address only inside the service's token table; the page
// receives the title, the device and Space names and nothing it could use to
// choose a target.
class RemoteDeviceTabProvider : public CommandBarProvider {
 public:
  // Tabs listed for an empty query and for a typed one. The section stays short
  // by default and grows only when the user asks for something.
  static constexpr size_t kMaxTabsEmptyQuery = 4;
  static constexpr size_t kMaxTabsQuery = 8;

  // Shown in the row's badge so the section is recognizable.
  static constexpr char kSectionLabel[] = "Other devices";

  std::vector<CommandBarRow> Provide(
      const CommandBarProviderContext& context) const override;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_REMOTE_DEVICE_TAB_PROVIDER_H_
