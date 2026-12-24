// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_url_policy.h"

#include "url/gurl.h"

namespace cloud_chrome::local_agent {

bool IsAllowedAgentUrl(const GURL& url) {
  if (!url.is_valid()) {
    return false;
  }
  if (url.spec() == "about:blank") {
    return true;
  }
  return url.SchemeIsHTTPOrHTTPS() && !url.has_username() &&
         !url.has_password();
}

}  // namespace cloud_chrome::local_agent
