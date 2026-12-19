// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/identity/login_callback.h"

#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/escape.h"
#include "url/gurl.h"

namespace cloud_chrome::identity {
namespace {

std::optional<std::string> Decode(std::string_view value) {
  std::string decoded = base::UnescapeURLComponent(
      value, base::UnescapeRule::NORMAL | base::UnescapeRule::SPACES |
                 base::UnescapeRule::URL_SPECIAL_CHARS_EXCEPT_PATH_SEPARATORS |
                 base::UnescapeRule::PATH_SEPARATORS |
                 base::UnescapeRule::REPLACE_PLUS_WITH_SPACE);
  if (decoded.empty()) {
    return std::nullopt;
  }
  return decoded;
}

}  // namespace

std::optional<LoginCallback> ParseLoginCallbackRequest(
    std::string_view request_line,
    std::string_view host_header,
    std::string_view expected_state) {
  if (host_header != "127.0.0.1:49152" || expected_state.empty() ||
      request_line.size() > 8192) {
    return std::nullopt;
  }

  const auto parts = base::SplitStringPiece(
      request_line, " ", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
  if (parts.size() != 3 || parts[0] != "GET" || parts[2] != "HTTP/1.1" ||
      !base::StartsWith(parts[1], "/callback?", base::CompareCase::SENSITIVE)) {
    return std::nullopt;
  }

  const GURL target("http://127.0.0.1:49152" + std::string(parts[1]));
  if (!target.is_valid() || target.path() != "/callback" ||
      target.has_ref() || target.has_username() || target.has_password()) {
    return std::nullopt;
  }

  std::optional<std::string> code;
  std::optional<std::string> state;
  std::optional<std::string> issuer;
  std::optional<std::string> error;
  bool saw_error_description = false;
  bool saw_error_uri = false;
  for (const auto parameter : base::SplitStringPiece(
           target.query(), "&", base::KEEP_WHITESPACE,
           base::SPLIT_WANT_ALL)) {
    const size_t equals = parameter.find('=');
    if (equals == std::string_view::npos || equals == 0) {
      return std::nullopt;
    }
    const std::string_view name = parameter.substr(0, equals);
    const auto value = Decode(parameter.substr(equals + 1));
    if (!value) {
      return std::nullopt;
    }
    if (name == "code" && !code) {
      code = *value;
    } else if (name == "state" && !state) {
      state = *value;
    } else if (name == "iss" && !issuer) {
      issuer = *value;
    } else if (name == "error" && !error) {
      error = *value;
    } else if (name == "error_description" && !saw_error_description) {
      saw_error_description = true;
      continue;
    } else if (name == "error_uri" && !saw_error_uri) {
      saw_error_uri = true;
      // These standard OAuth error companions are deliberately not surfaced.
      continue;
    } else {
      // Reject duplicate and unknown parameters, including OAuth error fields.
      return std::nullopt;
    }
  }
  if (!state || *state != expected_state ||
      (error.has_value() ? code.has_value() : !code.has_value())) {
    return std::nullopt;
  }
  return LoginCallback{.code = code ? std::move(*code) : std::string(),
                       .state = std::move(*state),
                       .issuer = std::move(issuer),
                       .error = std::move(error)};
}

}  // namespace cloud_chrome::identity
