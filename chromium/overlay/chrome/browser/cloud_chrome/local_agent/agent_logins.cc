// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_logins.h"

#include <algorithm>
#include <map>
#include <utility>

#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secret_store.h"
#include "chrome/browser/password_manager/chrome_password_manager_client.h"
#include "chrome/browser/ssl/chrome_security_state_util.h"
#include "components/password_manager/core/browser/form_fetcher_impl.h"
#include "components/password_manager/core/browser/password_form.h"
#include "components/password_manager/core/browser/password_form_digest.h"
#include "components/password_manager/core/browser/password_store/password_store_consumer.h"
#include "components/password_manager/core/browser/password_store/password_store_interface.h"
#include "components/password_manager/core/browser/password_store/stored_credential.h"
#include "components/security_state/core/security_state.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/ssl_status.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "crypto/sha2.h"
#include "net/base/url_util.h"
#include "net/cert/cert_status_flags.h"
#include "url/gurl.h"
#include "url/url_constants.h"

namespace cloud_chrome::local_agent {

namespace {

using password_manager::StoredCredential;

std::string Realm(const url::Origin& origin) {
  return origin.GetURL().spec();
}

// One look into the store for one origin. Owns itself until it has answered,
// and answers with nothing when the tab goes away first: the fetcher holds on
// to the tab's password client.
class Fetch final : public password_manager::FormFetcher::Consumer,
                    public content::WebContentsObserver {
 public:
  using Done = base::OnceCallback<void(base::span<const StoredCredential>)>;

  static void Start(content::WebContents* contents,
                    ChromePasswordManagerClient* client,
                    const url::Origin& origin,
                    Done done) {
    auto* fetch = new Fetch(contents, client, origin, std::move(done));
    fetch->fetcher_->AddConsumer(fetch);
    fetch->fetcher_->Fetch();
  }

  // password_manager::FormFetcher::Consumer:
  void OnFetchCompleted() override {
    if (!done_) {
      return;
    }
    // Later: the fetcher is still on the stack.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&Fetch::Answer, weak_factory_.GetWeakPtr()));
  }

  // content::WebContentsObserver:
  void WebContentsDestroyed() override {
    fetcher_->RemoveConsumer(this);
    fetcher_.reset();
    if (done_) {
      std::move(done_).Run({});
    }
    delete this;
  }

 private:
  Fetch(content::WebContents* contents,
        ChromePasswordManagerClient* client,
        const url::Origin& origin,
        Done done)
      : content::WebContentsObserver(contents),
        fetcher_(std::make_unique<password_manager::FormFetcherImpl>(
            password_manager::PasswordFormDigest(
                password_manager::PasswordForm::Scheme::kHtml,
                Realm(origin),
                origin.GetURL()),
            client,
            /*should_migrate_http_passwords=*/false)),
        done_(std::move(done)) {}
  ~Fetch() override = default;

  void Answer() {
    std::move(done_).Run(fetcher_->GetBestMatches());
    fetcher_->RemoveConsumer(this);
    delete this;
  }

  std::unique_ptr<password_manager::FormFetcherImpl> fetcher_;
  Done done_;
  base::WeakPtrFactory<Fetch> weak_factory_{this};
};

std::string LoginId(const StoredCredential& credential) {
  const std::string hash = crypto::SHA256HashString(base::StrCat(
      {credential.signon_realm, "\n",
       base::UTF16ToUTF8(credential.username_value)}));
  return "a-" + base::HexEncodeLower(base::as_byte_span(hash).first(4u));
}

// Both stores of the tab's profile, gathered.
class AllPasswords final : public password_manager::PasswordStoreConsumer {
 public:
  using Done = base::OnceCallback<void(std::vector<OtherSitePassword>)>;

  static void Start(ChromePasswordManagerClient* client,
                    const url::Origin& origin,
                    Done done) {
    auto* all = new AllPasswords(origin, std::move(done));
    for (password_manager::PasswordStoreInterface* store :
         {client->GetProfilePasswordStore(),
          client->GetAccountPasswordStore()}) {
      if (store) {
        ++all->waiting_;
        store->GetAllLogins(all->weak_factory_.GetWeakPtr());
      }
    }
    if (!all->waiting_) {
      all->Finish();
    }
  }

  // password_manager::PasswordStoreConsumer:
  void OnGetPasswordStoreResultsOrErrorFrom(
      password_manager::PasswordStoreInterface* store,
      base::expected<std::vector<StoredCredential>,
                     password_manager::PasswordStoreBackendError> results)
      override {
    if (results.has_value()) {
      for (const StoredCredential& credential : results.value()) {
        const url::Origin saved =
            url::Origin::Create(GURL(credential.signon_realm));
        if (credential.blocked_by_user || saved.opaque() ||
            credential.password_value.empty() ||
            IsSameSecretSite(saved, origin_)) {
          continue;
        }
        found_.push_back(
            {HashPassword(credential.password_value.value()), saved.host()});
      }
    }
    if (!--waiting_) {
      Finish();
    }
  }

 private:
  AllPasswords(const url::Origin& origin, Done done)
      : origin_(origin), done_(std::move(done)) {}

  void Finish() {
    std::move(done_).Run(std::move(found_));
    delete this;
  }

  const url::Origin origin_;
  Done done_;
  int waiting_ = 0;
  std::vector<OtherSitePassword> found_;
  base::WeakPtrFactory<AllPasswords> weak_factory_{this};
};

}  // namespace

bool IsSecureForSecrets(content::WebContents* contents,
                        const url::Origin& origin) {
  if (!contents || origin.opaque()) {
    return false;
  }
  if (origin.scheme() != url::kHttpsScheme &&
      !(origin.scheme() == url::kHttpScheme &&
        net::IsLocalhost(origin.GetURL()))) {
    return false;
  }
  content::NavigationEntry* entry =
      contents->GetController().GetLastCommittedEntry();
  if (!entry) {
    return false;
  }
  const content::SSLStatus& ssl = entry->GetSSL();
  if (net::IsCertStatusError(ssl.cert_status) ||
      (ssl.content_status &
       (content::SSLStatus::RAN_INSECURE_CONTENT |
        content::SSLStatus::RAN_CONTENT_WITH_CERT_ERRORS))) {
    return false;
  }
  return chrome_security_state::GetMaliciousContentStatus(contents) ==
         security_state::MALICIOUS_CONTENT_STATUS_NONE;
}

SavedLogin::SavedLogin() = default;
SavedLogin::SavedLogin(const SavedLogin&) = default;
SavedLogin& SavedLogin::operator=(const SavedLogin&) = default;
SavedLogin::~SavedLogin() = default;

void FindSavedLogins(
    content::WebContents* contents,
    const url::Origin& origin,
    base::OnceCallback<void(std::vector<SavedLogin>)> callback) {
  ChromePasswordManagerClient* client =
      ChromePasswordManagerClient::FromWebContents(contents);
  if (!client || !client->IsFillingEnabled(origin)) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(std::move(callback), std::vector<SavedLogin>()));
    return;
  }
  Fetch::Start(
      contents, client, origin,
      base::BindOnce(
          [](base::OnceCallback<void(std::vector<SavedLogin>)> callback,
             base::span<const StoredCredential> matches) {
            std::vector<SavedLogin> logins;
            for (const StoredCredential& credential : matches) {
              if (credential.password_value.empty() ||
                  credential.blocked_by_user) {
                continue;
              }
              SavedLogin login;
              login.id = LoginId(credential);
              login.username = credential.username_value;
              login.password = credential.password_value;
              login.match = credential.match_type.value_or(
                  affiliations::MatchType::kExact);
              login.host = std::string(GURL(credential.signon_realm).host());
              login.last_used = credential.date_last_used;
              // The same login in both stores is one.
              if (!std::ranges::contains(logins, login.id, &SavedLogin::id)) {
                logins.push_back(std::move(login));
              }
            }
            std::ranges::stable_sort(logins, std::ranges::greater(),
                                     &SavedLogin::last_used);
            std::move(callback).Run(std::move(logins));
          },
          std::move(callback)));
}

bool CanSaveLogin(content::WebContents* contents, const url::Origin& origin) {
  ChromePasswordManagerClient* client =
      ChromePasswordManagerClient::FromWebContents(contents);
  return client && origin.scheme() == url::kHttpsScheme &&
         client->IsSavingAndFillingEnabled(origin, std::nullopt);
}

void SaveLogin(content::WebContents* contents,
               const url::Origin& origin,
               const std::u16string& username,
               const password_manager::PasswordString& password) {
  ChromePasswordManagerClient* client =
      ChromePasswordManagerClient::FromWebContents(contents);
  if (!client || !client->GetProfilePasswordStore()) {
    return;
  }
  Fetch::Start(
      contents, client, origin,
      base::BindOnce(
          [](base::WeakPtr<content::WebContents> contents, url::Origin origin,
             std::u16string username,
             password_manager::PasswordString password,
             base::span<const StoredCredential> matches) {
            if (!contents) {
              return;
            }
            ChromePasswordManagerClient* client =
                ChromePasswordManagerClient::FromWebContents(contents.get());
            StoredCredential credential;
            credential.scheme = password_manager::PasswordForm::Scheme::kHtml;
            credential.signon_realm = Realm(origin);
            credential.url = origin.GetURL();
            credential.username_value = username;
            credential.date_created = base::Time::Now();
            const StoredCredential* old = nullptr;
            for (const StoredCredential& match : matches) {
              if (match.signon_realm == credential.signon_realm &&
                  match.username_value == username) {
                old = &match;
              }
            }
            if (old) {
              // What names the entry stays as it is.
              credential.url = old->url;
              credential.username_element = old->username_element;
              credential.password_element = old->password_element;
              credential.date_created = old->date_created;
              credential.in_store = old->in_store;
            }
            credential.password_value = password;
            credential.date_password_modified = base::Time::Now();
            credential.date_last_used = base::Time::Now();
            password_manager::PasswordStoreInterface* store =
                old && credential.IsUsingAccountStore()
                    ? client->GetAccountPasswordStore()
                    : client->GetProfilePasswordStore();
            if (!store) {
              return;
            }
            if (old) {
              store->UpdateLogin(std::move(credential));
            } else {
              store->AddLogin(std::move(credential));
            }
          },
          contents->GetWeakPtr(), origin, username, password));
}

std::string HashPassword(const std::u16string& password) {
  return crypto::SHA256HashString(base::UTF16ToUTF8(password));
}

void FindPasswordsOfOtherSites(
    content::WebContents* contents,
    const url::Origin& origin,
    base::OnceCallback<void(std::vector<OtherSitePassword>)> callback) {
  ChromePasswordManagerClient* client =
      ChromePasswordManagerClient::FromWebContents(contents);
  if (!client) {
    std::move(callback).Run({});
    return;
  }
  AllPasswords::Start(client, origin, std::move(callback));
}

}  // namespace cloud_chrome::local_agent
