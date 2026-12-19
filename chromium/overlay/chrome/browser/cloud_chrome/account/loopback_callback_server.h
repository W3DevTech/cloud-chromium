// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ACCOUNT_LOOPBACK_CALLBACK_SERVER_H_
#define CHROME_BROWSER_CLOUD_CHROME_ACCOUNT_LOOPBACK_CALLBACK_SERVER_H_

#include <atomic>
#include <memory>
#include <optional>
#include <string>

#include "base/files/scoped_file.h"
#include "chrome/browser/cloud_chrome/identity/login_callback.h"

namespace cloud_chrome::account {

// The registered PKCE redirect is http://127.0.0.1:49152/callback.
inline constexpr char kLoopbackRedirectUri[] =
    "http://127.0.0.1:49152/callback";

// Listens on 127.0.0.1:49152. Returns an invalid fd when the port is taken.
base::ScopedFD CreateCallbackSocket();

// Blocks (call from a MayBlock thread pool task) until the browser delivers
// the authorization callback whose state is `expected_state`, `cancelled` is
// set, or five minutes pass. After accepting the callback it also serves the
// "Sign-in complete" page the browser is redirected to.
std::optional<identity::LoginCallback> WaitForCallback(
    base::ScopedFD server_fd,
    std::string expected_state,
    std::shared_ptr<std::atomic_bool> cancelled);

}  // namespace cloud_chrome::account

#endif  // CHROME_BROWSER_CLOUD_CHROME_ACCOUNT_LOOPBACK_CALLBACK_SERVER_H_
