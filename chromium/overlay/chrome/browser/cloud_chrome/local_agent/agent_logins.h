// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_LOGINS_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_LOGINS_H_

#include <memory>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "components/affiliations/core/browser/match_type.h"
#include "components/password_manager/core/browser/password_string.h"
#include "url/origin.h"

namespace content {
class WebContents;
}

// The saved passwords of a tab's profile, as the local agent needs them: the
// password manager's own store and its own matching. Nothing here is logged.
namespace cloud_chrome::local_agent {

// Whether a password may be typed or filled on the page the tab shows, at
// `origin`: https (or loopback), no certificate error, no unsafe content and no
// Safe Browsing warning.
bool IsSecureForSecrets(content::WebContents* contents,
                        const url::Origin& origin);

struct SavedLogin {
  SavedLogin();
  SavedLogin(const SavedLogin&);
  SavedLogin& operator=(const SavedLogin&);
  ~SavedLogin();

  // Short, for the agent to name one account with.
  std::string id;
  std::u16string username;
  password_manager::PasswordString password;
  affiliations::MatchType match = affiliations::MatchType::kExact;
  // The host it was saved for.
  std::string host;
  base::Time last_used;
};

// The logins for `origin`, the one used last first. None when the password
// manager may not fill there. Answers later, also when the tab goes away.
void FindSavedLogins(
    content::WebContents* contents,
    const url::Origin& origin,
    base::OnceCallback<void(std::vector<SavedLogin>)> callback);

// Whether a save may be offered for the page at `origin`.
bool CanSaveLogin(content::WebContents* contents, const url::Origin& origin);

// Saves the login in the tab's profile, over the one with the same username
// for this origin.
void SaveLogin(content::WebContents* contents,
               const url::Origin& origin,
               const std::u16string& username,
               const password_manager::PasswordString& password);

// A password saved in the tab's profile, as a hash, and its site's host.
struct OtherSitePassword {
  std::string hash;
  std::string host;
};
std::string HashPassword(const std::u16string& password);
// Every saved password of another site than that of `origin`.
void FindPasswordsOfOtherSites(
    content::WebContents* contents,
    const url::Origin& origin,
    base::OnceCallback<void(std::vector<OtherSitePassword>)> callback);

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_LOGINS_H_
