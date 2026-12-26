// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/launcher_credentials.h"

#include <utility>

#include "base/functional/bind.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"

namespace cloud_chrome::cloud_tabs {

LauncherCredentials::LauncherCredentials() = default;
LauncherCredentials::~LauncherCredentials() = default;

void LauncherCredentials::Get(Callback callback) {
  launcher::CloudLauncherClient* client = launcher::CloudLauncherClient::Get();
  if (!client) {
    machines::Credentials credentials;
    credentials.error = "Cloud browsing is not available.";
    std::move(callback).Run(std::move(credentials));
    return;
  }
  client->EnsureSandbox(base::BindOnce(&LauncherCredentials::OnSandbox,
                                       weak_factory_.GetWeakPtr(),
                                       std::move(callback)));
}

scoped_refptr<network::SharedURLLoaderFactory>
LauncherCredentials::loader_factory() {
  return g_browser_process->shared_url_loader_factory();
}

void LauncherCredentials::OnSandbox(Callback callback,
                                    const launcher::SandboxStatus& status) {
  machines::Credentials credentials;
  if (status.kind != launcher::SandboxStatus::Kind::kRunning) {
    credentials.error = status.message;
  } else {
    credentials.origin = status.worker_origin;
    credentials.bearer = status.session_token;
  }
  std::move(callback).Run(std::move(credentials));
}

}  // namespace cloud_chrome::cloud_tabs
