// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_secret_store.h"

#include <array>
#include <utility>

#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "components/password_manager/core/browser/password_store/psl_matching_helper.h"
#include "crypto/random.h"
#include "crypto/sha2.h"

namespace cloud_chrome::local_agent {

bool IsSameSecretSite(const url::Origin& bound, const url::Origin& target) {
  if (bound.opaque() || target.opaque()) {
    return false;
  }
  if (bound == target) {
    return true;
  }
  return bound.scheme() == url::kHttpsScheme &&
         password_manager::IsPublicSuffixDomainMatch(bound.GetURL().spec(),
                                                     target.GetURL().spec());
}

Secret::Secret() = default;
Secret::Secret(Secret&&) = default;
Secret& Secret::operator=(Secret&&) = default;
Secret::~Secret() = default;

SecretStore::SecretStore() = default;
SecretStore::~SecretStore() = default;

std::string SecretStore::Add(Secret secret) {
  KeepHeapOutOfCrashDumps();
  std::array<uint8_t, 16> random;
  crypto::RandBytes(random);
  std::string ref = base::StrCat({"secret-", base::HexEncodeLower(random)});
  secret.used_at = base::Time::Now();
  secret.order = ++next_order_;
  secrets_.emplace(ref, std::move(secret));
  return ref;
}

void SecretStore::Prune() {
  const base::Time now = base::Time::Now();
  std::erase_if(secrets_, [&](const auto& entry) {
    return now - entry.second.used_at >= kIdle;
  });
  std::erase_if(tries_, [&](const Tries& one) {
    return now - one.at >= kTriesWindow;
  });
}

const Secret* SecretStore::Find(std::string_view ref,
                                const std::string& program,
                                const base::FilePath& profile) {
  Prune();
  const auto it = secrets_.find(ref);
  return it != secrets_.end() && it->second.program == program &&
                 it->second.profile == profile
             ? &it->second
             : nullptr;
}

const Secret* SecretStore::FindPassword(const std::string& program,
                                        const base::FilePath& profile,
                                        const url::Origin& origin,
                                        std::string* ref,
                                        std::u16string_view username) {
  Prune();
  const Secret* found = nullptr;
  for (const auto& [id, secret] : secrets_) {
    if (secret.kind == mojom::AgentSecretKind::kPassword &&
        !secret.unproven && secret.program == program &&
        secret.profile == profile &&
        (username.empty() ||
         base::EqualsCaseInsensitiveASCII(secret.username, username)) &&
        IsSameSecretSite(secret.origin, origin) &&
        (!found || secret.order > found->order)) {
      found = &secret;
      *ref = id;
    }
  }
  return found;
}

void SecretStore::Prove(std::string_view ref) {
  if (const auto it = secrets_.find(ref); it != secrets_.end()) {
    it->second.unproven = false;
  }
}

void SecretStore::Touch(std::string_view ref) {
  if (const auto it = secrets_.find(ref); it != secrets_.end()) {
    it->second.used_at = base::Time::Now();
  }
}

void SecretStore::Remove(std::string_view ref) {
  if (const auto it = secrets_.find(ref); it != secrets_.end()) {
    secrets_.erase(it);
  }
}

void SecretStore::DropProgram(const std::string& program,
                              const base::FilePath& profile) {
  std::erase_if(secrets_, [&](const auto& entry) {
    return entry.second.program == program && entry.second.profile == profile;
  });
}

void SecretStore::DropProfile(const base::FilePath& profile) {
  std::erase_if(secrets_, [&](const auto& entry) {
    return entry.second.profile == profile;
  });
}

void SecretStore::Clear() {
  secrets_.clear();
}

bool SecretStore::CountTry(const base::FilePath& profile,
                           const url::Origin& origin,
                           const password_manager::PasswordString& value) {
  Prune();
  const std::string hash =
      crypto::SHA256HashString(base::UTF16ToUTF8(value.value()));
  const size_t count = std::ranges::count_if(tries_, [&](const Tries& one) {
    return one.profile == profile && one.value == hash &&
           IsSameSecretSite(one.origin, origin);
  });
  if (count >= kMaxTries) {
    return false;
  }
  tries_.push_back({profile, origin, hash, base::Time::Now()});
  return true;
}

void SecretStore::ForgetTries(const base::FilePath& profile,
                              const url::Origin& origin,
                              const password_manager::PasswordString& value) {
  const std::string hash =
      crypto::SHA256HashString(base::UTF16ToUTF8(value.value()));
  std::erase_if(tries_, [&](const Tries& one) {
    return one.profile == profile && one.value == hash &&
           IsSameSecretSite(one.origin, origin);
  });
}

void SecretStore::UncountTry(const base::FilePath& profile,
                             const url::Origin& origin,
                             const password_manager::PasswordString& value) {
  const std::string hash =
      crypto::SHA256HashString(base::UTF16ToUTF8(value.value()));
  for (auto it = tries_.end(); it != tries_.begin();) {
    --it;
    if (it->profile == profile && it->value == hash &&
        IsSameSecretSite(it->origin, origin)) {
      tries_.erase(it);
      return;
    }
  }
}

}  // namespace cloud_chrome::local_agent
