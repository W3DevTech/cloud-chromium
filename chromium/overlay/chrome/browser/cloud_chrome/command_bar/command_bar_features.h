// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_FEATURES_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_FEATURES_H_

#include "base/feature_list.h"

namespace cloud_chrome::command_bar {

// Gates the whole Space-aware command bar. On by default: the Labs toggle
// (`cloud_chrome.browsing_enabled` / --enable-cloud-browsing) is the only
// user-facing switch, and with it on the bar is available. This flag is a
// developer override that can force the bar off entirely
// (--disable-features=CloudChromeCommandBar), for example to compare stock
// behavior; a developer can also force it on with
// --enable-features=CloudChromeCommandBar, which does not bypass the Labs
// toggle.
BASE_DECLARE_FEATURE(kCloudChromeCommandBar);

// Gates the cloud rows (cloud tabs and their status rows) and the Move rows.
// On by default: the browser holds no product session of its own, so the
// source is the disabled provider and the bar shows those rows DISABLED with
// their stable reasons rather than hiding them or pretending they work.
// This flag is a developer override that can force the rows off entirely
// (--disable-features=CloudChromeCommandBarCloudRows); it cannot enable any
// real cloud data, which needs WP-12 (browser-side product session).
BASE_DECLARE_FEATURE(kCloudChromeCommandBarCloudRows);

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_FEATURES_H_
