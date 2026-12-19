// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_chrome_remote/worker_origin.h"

#include "base/strings/string_util.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_constants.h"

namespace cloud_chrome::remote {

std::optional<WorkerOrigin> ParseWorkerOrigin(std::string_view configured) {
  // Reject alternative authority/path syntax that the general URL parser can
  // recover, including an empty userinfo marker and backslash separators.
  constexpr std::string_view kHttpsPrefix = "https://";
  if (!base::StartsWith(configured, kHttpsPrefix,
                        base::CompareCase::INSENSITIVE_ASCII) ||
      configured.size() > 2048 ||
      configured.find_first_of("@\\ \t\n\r") != std::string_view::npos) {
    return std::nullopt;
  }
  const auto authority = configured.substr(kHttpsPrefix.size());
  const size_t slash = authority.find('/');
  if (authority.empty() || slash == 0 ||
      (slash != std::string_view::npos && slash + 1 != authority.size())) {
    return std::nullopt;
  }
  const GURL url(configured);
  if (!url.is_valid() || !url.SchemeIs(url::kHttpsScheme) ||
      !url.has_host() || url.has_username() || url.has_password() ||
      url.path() != "/" || url.has_query() || url.has_ref() ||
      url.EffectiveIntPort() == 0) {
    return std::nullopt;
  }
  // This origin appears in a CSP directive. Admit DNS-shaped hosts and parsed
  // IP literals so nothing besides the canonical host/port enters that policy.
  constexpr std::string_view kDnsHostCharacters =
      "abcdefghijklmnopqrstuvwxyz0123456789.-";
  if (!url.HostIsIPAddress() &&
      url.host().find_first_not_of(kDnsHostCharacters) != std::string_view::npos) {
    return std::nullopt;
  }
  GURL::Replacements socket_scheme;
  socket_scheme.SetSchemeStr(url::kWssScheme);
  return WorkerOrigin{.https = url::Origin::Create(url).Serialize(),
                      .wss = url::Origin::Create(
                                 url.ReplaceComponents(socket_scheme))
                                 .Serialize()};
}

}  // namespace cloud_chrome::remote
