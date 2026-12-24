// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_ONBOARDING_WINDOW_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_ONBOARDING_WINDOW_H_

#include "base/functional/callback.h"

class Profile;

namespace base {
class CommandLine;
}  // namespace base

namespace views {
class Widget;
}  // namespace views

// The onboarding page in a window of its own: no tabs, sidebar, toolbar or
// address bar, a fixed size, centred. Modelled on the profile picker.
namespace cloud_chrome::onboarding_window {

// Runs with true when the browser should open, false when the app is quitting.
using LaunchCallback = base::OnceCallback<void(bool proceed)>;

// Called when a browser window is about to be launched for `profile`. Returns
// true when the onboarding window takes the place of that launch: it opens (or
// comes to the front) and runs `launch` once it is finished or closed. A later
// launch with nothing to open only brings the window to the front.
bool MaybeHoldBrowserLaunch(const base::CommandLine& command_line,
                            Profile* profile,
                            bool is_process_startup,
                            LaunchCallback launch);

// Opens the window over the browser (Settings, Labs), or brings it forward.
void Show(Profile* profile);

// Whether the window is on screen or coming.
bool IsOpen();

// The open window, or null.
views::Widget* GetWidgetForTesting();

}  // namespace cloud_chrome::onboarding_window

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_ONBOARDING_WINDOW_H_
