// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_BROWSING_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_BROWSING_H_

class Profile;

namespace cloud_chrome {

// Whether the experimental cloud browsing features (the cloud tab and Move
// rows in the command bar, and chrome://cloud-chrome-status) may run for
// `profile`. Reads the chrome://settings/labs preference, off by default; the
// --enable-cloud-browsing switch force-enables it for tests and automation.
bool IsCloudBrowsingEnabled(const Profile* profile);

// Whether Spaces (the Space sidebar, the Spaces overview, Alt+S quick
// switching and the Space-aware command bar) are on for `profile`. Reads the
// chrome://settings/appearance preference, on by default. --enable-cloud-
// browsing forces Spaces on; otherwise --disable-spaces forces them off.
bool IsSpacesEnabled(const Profile* profile);

// Whether a normal tabbed window of `profile` uses the Space layout: the
// full-height sidebar, the Spaces button and overview, and one visible window
// per Space. Off-the-record profiles keep the stock window.
bool IsSpaceLayoutEnabled(const Profile* profile);

}  // namespace cloud_chrome

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_BROWSING_H_
