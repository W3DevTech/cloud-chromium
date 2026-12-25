// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_url_policy.h"

#include <string>

#include "base/command_line.h"
#include "base/strings/string_util.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace cloud_chrome::local_agent {

bool IsOutOfReachUrl(const GURL& url) {
  if (!url.SchemeIsHTTPOrHTTPS()) {
    return false;
  }
  std::string host(url.host());
  if (host.ends_with('.')) {
    host.pop_back();
  }
  if (host == "chromewebstore.google.com" || host == "passwords.google.com" ||
      (host == "chrome.google.com" &&
       base::StartsWith(url.path(), "/webstore",
                        base::CompareCase::INSENSITIVE_ASCII))) {
    return true;
  }
  if (host == "cloudchromium.w3dev.app") {
    return true;
  }
  // An install pointed at another account site.
  const std::string named =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "cloud-chrome-product-origin");
  return !named.empty() && url::Origin::Create(GURL(named))
                               .IsSameOriginWith(url::Origin::Create(url));
}

bool IsAllowedAgentUrl(const GURL& url) {
  if (!url.is_valid() || IsOutOfReachUrl(url)) {
    return false;
  }
  if (url.spec() == "about:blank") {
    return true;
  }
  return url.SchemeIsHTTPOrHTTPS() && !url.has_username() &&
         !url.has_password();
}

}  // namespace cloud_chrome::local_agent
