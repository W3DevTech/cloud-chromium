// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ENTRY_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ENTRY_H_

class BrowserWindowInterface;

namespace cloud_chrome::command_bar {

// The single Chromium-core hook of the command bar. Returns true when the bar
// handled a user new-tab command (it opened, or an already-open bar was
// focused); the caller must then NOT create a tab. Returns false for stock
// behavior: the feature is off, the window is not a normal non-off-the-record
// window with a tab strip, it is not a registered Space window, or no views
// host exists yet.
//
// Called from exactly two sites, both the user-command path: the IDC_NEW_TAB
// case in BrowserCommandController and the kActionNewTab action. Programmatic
// callers of chrome::NewTab (extensions, web-app launch, closing the last
// grouped tab, ...) never reach it and keep creating real tabs.
bool MaybeShowCommandBar(BrowserWindowInterface* browser);

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ENTRY_H_
