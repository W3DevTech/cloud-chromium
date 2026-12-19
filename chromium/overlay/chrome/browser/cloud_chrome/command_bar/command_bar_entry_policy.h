// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ENTRY_POLICY_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ENTRY_POLICY_H_

namespace cloud_chrome::command_bar {

// Plain facts about a window that is about to create a new tab on a user
// command. A thin adapter (MaybeShowCommandBar) fills it from the window, so
// the decision itself is a pure function with unit tests.
struct CommandBarEntryFacts {
  // kCloudChromeCommandBar is enabled.
  bool feature_enabled = false;
  // BrowserWindowInterface::TYPE_NORMAL. Excludes popups, app and app-popup
  // windows, devtools and picture-in-picture.
  bool normal_window = false;
  // The profile is off-the-record (incognito, guest, ...). Those keep the
  // stock new tab.
  bool off_the_record = false;
  // WindowFeatureController supports the tab strip, so the window shows tabs
  // at all. Windows without one keep the stock behavior.
  bool supports_tab_strip = false;
  // The window owns a CommandBarService. That implies a Space service existed
  // when the window was created.
  bool has_service = false;
};

// True when a user new-tab command in this window should open the command bar
// (when the service can show it) instead of creating a blank tab. False means
// the caller must run the stock new-tab path unchanged.
bool ShouldOfferCommandBar(const CommandBarEntryFacts& facts);

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ENTRY_POLICY_H_
