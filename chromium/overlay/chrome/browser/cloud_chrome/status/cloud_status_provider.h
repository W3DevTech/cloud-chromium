// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_STATUS_CLOUD_STATUS_PROVIDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_STATUS_CLOUD_STATUS_PROVIDER_H_

#include <vector>

#include "chrome/browser/cloud_chrome/status/cloud_status_model.h"

class BrowserWindowInterface;

namespace cloud_chrome::status {

// Gathers the checklist inputs for `window` from existing native state only:
// the Labs preference, the window's command bar service, and the Spaces
// registry, binding and control-lease registries. Rows without a native datum
// (relaunch pending, sign-in, control plane, last error) are left empty on
// purpose; the mapping reports them as unknown. Pure presentation state; this
// never mutates anything and never contacts any server.
CloudStatusInputs ComputeCloudStatusInputs(BrowserWindowInterface* window);

// The full checklist for `window`.
std::vector<CloudStatusCheck> BuildCloudStatusChecks(
    BrowserWindowInterface* window);

}  // namespace cloud_chrome::status

#endif  // CHROME_BROWSER_CLOUD_CHROME_STATUS_CLOUD_STATUS_PROVIDER_H_
