// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_URL_POLICY_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_URL_POLICY_H_

class GURL;

namespace cloud_chrome::local_agent {

// The addresses a local agent may load and read: web pages (http, https)
// without a user name or password, and about:blank.
// Whether an agent may open and read `url`.
bool IsAllowedAgentUrl(const GURL& url);

// Pages of the person's own that no agent gets to: the store, the stored
// passwords and our account site. They would hand over more than the profile's
// sites, and add to what the browser runs.
bool IsOutOfReachUrl(const GURL& url);

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_URL_POLICY_H_
