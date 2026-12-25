// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SECRET_STORE_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SECRET_STORE_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/time/time.h"
#include "chrome/common/cloud_chrome/agent_actions.mojom.h"
#include "components/password_manager/core/browser/password_string.h"
#include "url/origin.h"

namespace cloud_chrome::local_agent {

// Whether a secret of `bound` may go to `target`: the same origin, or https
// and the same registered domain and port, as a saved login of the same site
// is used. Loopback and addresses without a registered domain: the same origin.
bool IsSameSecretSite(const url::Origin& bound, const url::Origin& target);

// What the person typed for an agent, which it can only name. In memory only.
struct Secret {
  Secret();
  Secret(Secret&&);
  Secret& operator=(Secret&&);
  ~Secret();

  // The agent program it was typed for, and the profile. All temporary
  // profiles of one program are one: an empty path.
  std::string program;
  base::FilePath profile;
  url::Origin origin;
  // kPassword or kCode.
  mojom::AgentSecretKind kind = mojom::AgentSecretKind::kPassword;
  password_manager::PasswordString value;
  // Of a password, when one was given. No secret.
  std::u16string username;
  // Typed for a new-password field, and no page has shown yet that the site
  // took it: it goes only where the agent names it, never by signing in.
  bool unproven = false;
  // A code goes only into the fields that were named when it was asked for.
  std::string document_token;
  std::vector<int32_t> nodes;
  base::Time used_at;
  // The order they came in.
  uint64_t order = 0;
};

// The references to secrets, and how often each value has been tried.
class SecretStore {
 public:
  // A reference not used for this long is gone.
  static constexpr base::TimeDelta kIdle = base::Hours(8);
  // The same value is filled no more often than this, by anyone, so that the
  // account is not locked.
  static constexpr size_t kMaxTries = 5;
  static constexpr base::TimeDelta kTriesWindow = base::Minutes(10);

  SecretStore();
  SecretStore(const SecretStore&) = delete;
  SecretStore& operator=(const SecretStore&) = delete;
  ~SecretStore();

  // Returns the new reference: "secret-" and 128 random bits.
  std::string Add(Secret secret);
  // Null when it is gone or belongs to another program or profile.
  const Secret* Find(std::string_view ref,
                     const std::string& program,
                     const base::FilePath& profile);
  // The newest proven password for the site of `origin`, of `username` when
  // one is given; the reference in `ref`.
  const Secret* FindPassword(const std::string& program,
                             const base::FilePath& profile,
                             const url::Origin& origin,
                             std::string* ref,
                             std::u16string_view username = {});
  // The site took it.
  void Prove(std::string_view ref);
  // It has been used now.
  void Touch(std::string_view ref);
  void Remove(std::string_view ref);
  // Stop: all of this program's in this profile.
  void DropProgram(const std::string& program, const base::FilePath& profile);
  void DropProfile(const base::FilePath& profile);
  void Clear();
  size_t size() const { return secrets_.size(); }

  // Counts a fill of `value` on the site of `origin`. False, and not counted,
  // when it has been tried too often.
  bool CountTry(const base::FilePath& profile,
                const url::Origin& origin,
                const password_manager::PasswordString& value);
  // Takes back the last count: the value never reached the page.
  void UncountTry(const base::FilePath& profile,
                  const url::Origin& origin,
                  const password_manager::PasswordString& value);
  // The value was seen to sign in: none of its tries at the site count.
  void ForgetTries(const base::FilePath& profile,
                   const url::Origin& origin,
                   const password_manager::PasswordString& value);

 private:
  struct Tries {
    base::FilePath profile;
    url::Origin origin;
    // A hash of the value.
    std::string value;
    base::Time at;
  };

  void Prune();

  std::map<std::string, Secret, std::less<>> secrets_;
  std::vector<Tries> tries_;
  uint64_t next_order_ = 0;
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SECRET_STORE_H_
