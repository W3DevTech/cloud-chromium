// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_IDENTITY_LOGIN_CALLBACK_H_
#define CHROME_BROWSER_CLOUD_CHROME_IDENTITY_LOGIN_CALLBACK_H_

#include <optional>
#include <string>
#include <string_view>

namespace cloud_chrome::identity {

// The Dex public client is registered to this IPv4 loopback redirect. Keep
// parsing strict: this callback carries an authorization code and must only be
// consumed by the native login flow that created `expected_state`.
struct LoginCallback {
  std::string code;
  std::string state;
  std::optional<std::string> issuer;
  std::optional<std::string> error;
};

std::optional<LoginCallback> ParseLoginCallbackRequest(
    std::string_view request_line,
    std::string_view host_header,
    std::string_view expected_state);

}  // namespace cloud_chrome::identity

#endif  // CHROME_BROWSER_CLOUD_CHROME_IDENTITY_LOGIN_CALLBACK_H_
