// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_SPACE_COMMAND_BAR_ENVIRONMENT_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_SPACE_COMMAND_BAR_ENVIRONMENT_H_

#include <memory>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"

class BrowserWindowInterface;

namespace cloud_chrome::spaces {
class SpaceBrowserService;
}  // namespace cloud_chrome::spaces

namespace cloud_chrome::command_bar {

// Creates the per-window command bar model backed by the browser-process
// SpaceBrowserService, or returns null when the bar must not exist for this
// window: the kCloudChromeCommandBar feature is off, `service` is null, the
// window is not TYPE_NORMAL, or its profile is off-the-record. A null result
// means stock new-tab behavior; no off-the-record window ever gets a bar.
//
// Ownership: the caller owns the service for the window's lifetime (the
// per-window EmbedderBrowserWindowFeatures holder). The service keeps only a
// weak pointer to `service` and never dereferences `window` itself; it reaches
// windows only through SpaceRegistry bindings, so a destroyed window resolves
// to "unregistered" rather than a dangling access.
std::unique_ptr<CommandBarService> MaybeCreateCommandBarService(
    spaces::SpaceBrowserService* service,
    BrowserWindowInterface* window);

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_SPACE_COMMAND_BAR_ENVIRONMENT_H_
