// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_MENU_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_MENU_H_

#include <memory>
#include <string>

#include "base/functional/callback.h"

namespace content {
class WebContents;
}  // namespace content

namespace ui {
class SimpleMenuModel;
}  // namespace ui

namespace cloud_chrome::cloud_tabs {

// The tab menu's item that moves a tab to another computer, stops that move or
// brings the tab back.

// Adds the item to `menu` as `command_id`, when `contents` has one. With more
// than one computer to choose from it opens a submenu, which is returned for
// the caller to keep as long as `menu`; `chosen` runs for a choice there.
std::unique_ptr<ui::SimpleMenuModel> AddCloudTabMenuItem(
    ui::SimpleMenuModel* menu,
    int command_id,
    content::WebContents* contents,
    base::RepeatingCallback<void(const std::string& machine_id)> chosen);

bool IsCloudTabMenuItemEnabled(content::WebContents* contents);

// The item was chosen. A move goes to the computer the last menu named for this
// tab, or to the only one there is.
void RunCloudTabMenuItem(content::WebContents* contents);

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_MENU_H_
