// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_LAUNCHER_CREDENTIALS_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_LAUNCHER_CREDENTIALS_H_

#include "base/memory/weak_ptr.h"
#include "chrome/browser/cloud_chrome/machines/credential_source.h"

namespace cloud_chrome::launcher {
struct SandboxStatus;
}  // namespace cloud_chrome::launcher

namespace cloud_chrome::cloud_tabs {

// The hosted cloud's credentials: the launcher starts or wakes this install's
// sandbox and answers with its address and token.
class LauncherCredentials : public machines::CredentialSource {
 public:
  LauncherCredentials();
  LauncherCredentials(const LauncherCredentials&) = delete;
  LauncherCredentials& operator=(const LauncherCredentials&) = delete;
  ~LauncherCredentials() override;

  // machines::CredentialSource:
  void Get(Callback callback) override;
  scoped_refptr<network::SharedURLLoaderFactory> loader_factory() override;

 private:
  void OnSandbox(Callback callback, const launcher::SandboxStatus& status);

  base::WeakPtrFactory<LauncherCredentials> weak_factory_{this};
};

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_LAUNCHER_CREDENTIALS_H_
