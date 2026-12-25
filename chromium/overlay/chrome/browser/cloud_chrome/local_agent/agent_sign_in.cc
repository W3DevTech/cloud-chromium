// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_sign_in.h"

#include <algorithm>
#include <array>
#include <utility>

#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/cancelable_task_tracker.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_logins.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_page.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/password_manager/chrome_password_manager_client.h"
#include "chrome/browser/profiles/profile.h"
#include "components/device_reauth/device_authenticator.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_types.h"
#include "components/url_formatter/elide_url.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "crypto/random.h"
#include "net/base/registry_controlled_domains/registry_controlled_domain.h"
#include "url/url_constants.h"

namespace cloud_chrome::local_agent {

namespace {

using Kind = mojom::AgentSecretKind;

// What "the same site" is, as a key.
std::string SiteId(const url::Origin& origin) {
  const std::string domain =
      net::registry_controlled_domains::GetDomainAndRegistry(
          origin,
          net::registry_controlled_domains::INCLUDE_PRIVATE_REGISTRIES);
  if (origin.scheme() != url::kHttpsScheme || domain.empty()) {
    return origin.Serialize();
  }
  return base::StrCat({domain, ":", base::NumberToString(origin.port())});
}

AgentSignIn::Outcome Answered(std::string_view status) {
  AgentSignIn::Outcome outcome;
  outcome.result.Set("status", status);
  return outcome;
}

AgentSignIn::Outcome Failure(std::string_view reason, bool input_sent = false) {
  AgentSignIn::Outcome outcome;
  outcome.failure = reason;
  outcome.input_sent = input_sent;
  return outcome;
}

AgentSignIn::Outcome Waiting(const std::string& ask_id) {
  AgentSignIn::Outcome outcome = Answered("waiting");
  outcome.result.Set("askId", ask_id);
  return outcome;
}

const char* KindName(Kind kind) {
  switch (kind) {
    case Kind::kUsername:
      return "username";
    case Kind::kPassword:
      return "password";
    case Kind::kCode:
      return "code";
  }
}

// What "Don't sign in" holds for: the task, or the session without one.
std::string TaskKey(const std::string& session_id, const std::string& task_id) {
  return base::StrCat({session_id, "/", task_id});
}

// The frame of the document the command names, while the tab still shows it.
content::RenderFrameHost* FrameOf(const AgentSignIn::Context& context,
                                  const std::string& document_token) {
  AgentPage* page = context.contents
                        ? AgentPage::FromWebContents(context.contents.get())
                        : nullptr;
  return page ? page->FrameOfDocument(document_token) : nullptr;
}

int32_t NodeOf(const SecretRequest& request, Kind kind) {
  for (const SecretField& field : request.fields) {
    if (field.kind == kind) {
      return field.node;
    }
  }
  return 0;
}

mojom::AgentSecretFieldPtr Field(int32_t node,
                                 Kind kind,
                                 std::string value,
                                 bool saved) {
  return mojom::AgentSecretField::New(node, kind, std::move(value), saved);
}

}  // namespace

// Says when the page asked about is left for another site, or closes. A code
// is asked for one document: then also when that one is replaced.
class PageWatcher final : public content::WebContentsObserver {
 public:
  PageWatcher(content::WebContents* contents,
              url::Origin origin,
              std::string document_token,
              base::RepeatingCallback<void(bool)> left)
      : content::WebContentsObserver(contents),
        origin_(std::move(origin)),
        document_token_(std::move(document_token)),
        left_(std::move(left)) {}

  void DidFinishNavigation(content::NavigationHandle* navigation) override {
    if (!navigation->HasCommitted() || navigation->IsSameDocument()) {
      return;
    }
    if (navigation->IsInPrimaryMainFrame() &&
        !IsSameSecretSite(origin_, navigation->GetRenderFrameHost()
                                       ->GetLastCommittedOrigin())) {
      left_.Run(/*closed=*/false);
      return;
    }
    if (document_token_.empty()) {
      return;
    }
    bool there = false;
    web_contents()->GetPrimaryMainFrame()->ForEachRenderFrameHost(
        [&](content::RenderFrameHost* frame) {
          there |= frame->GetDocumentToken().ToString() == document_token_;
        });
    if (!there) {
      left_.Run(/*closed=*/true);
    }
  }
  void WebContentsDestroyed() override { left_.Run(/*closed=*/true); }

 private:
  const url::Origin origin_;
  const std::string document_token_;
  const base::RepeatingCallback<void(bool)> left_;
};

struct AgentSignIn::Pending {
  SecretAsk ask;
  std::string program;
  std::string session_id;
  std::string task_id;
  url::Origin origin;
  base::WeakPtr<content::WebContents> contents;
  std::string document_token;
  std::vector<std::pair<int32_t, Kind>> fields;
  // The reference the agent says the site refused.
  std::string replaces;
  // There is a saved login or a reference already, so that the person is only
  // asked when the fields are for a new password.
  bool has_saved = false;
  bool announced = false;
  // login.fill asked, not secret.ask.
  bool from_sign_in = false;
  // The mark this ask set, taken back if it turns out to be about a new
  // password, not the one filled last.
  std::string refused_mark;
  // What the answer made.
  std::string secret_ref;
  // Logins of other domains of the company, by the id on the card.
  std::map<std::string, SavedLogin> others;
  std::vector<OtherSitePassword> other_passwords;
  std::unique_ptr<PageWatcher> watcher;
  std::unique_ptr<device_reauth::DeviceAuthenticator> authenticator;
  base::CancelableTaskTracker tracker;
};

SecretAsk::SecretAsk() = default;
SecretAsk::SecretAsk(const SecretAsk&) = default;
SecretAsk& SecretAsk::operator=(const SecretAsk&) = default;
SecretAsk::~SecretAsk() = default;

AgentSignIn::Context::Context() = default;
AgentSignIn::Context::Context(const Context&) = default;
AgentSignIn::Context& AgentSignIn::Context::operator=(const Context&) =
    default;
AgentSignIn::Context::~Context() = default;

AgentSignIn::Outcome::Outcome() = default;
AgentSignIn::Outcome::Outcome(Outcome&&) = default;
AgentSignIn::Outcome& AgentSignIn::Outcome::operator=(Outcome&&) = default;
AgentSignIn::Outcome::~Outcome() = default;

AgentSignIn::AgentSignIn() = default;
AgentSignIn::~AgentSignIn() = default;

void AgentSignIn::SignIn(Context context, SecretRequest request, Done done) {
  content::RenderFrameHost* frame = FrameOf(context, request.document_token);
  if (!frame) {
    std::move(done).Run(Failure("gone"));
    return;
  }
  const url::Origin origin = frame->GetLastCommittedOrigin();
  if (!IsSecureForSecrets(context.contents.get(), origin)) {
    std::move(done).Run(Failure("not_secure"));
    return;
  }
  const int32_t username_node = NodeOf(request, Kind::kUsername);
  const int32_t password_node = NodeOf(request, Kind::kPassword);
  // What the person typed for this site comes first.
  const std::u16string wanted = base::UTF8ToUTF16(request.username);
  const SiteKey key{context.program, context.shared_profile, SiteId(origin)};
  std::string ref;
  const Secret* secret =
      request.account_id.empty()
          ? store_.FindPassword(context.program, context.shared_profile,
                                origin, &ref, wanted)
          : nullptr;
  if (secret &&
      !(password_node && IsRefused(key, secret->value.value()))) {
    std::vector<mojom::AgentSecretFieldPtr> fields;
    base::DictValue result = base::DictValue().Set("status", "filled").Set(
        "source", "typed");
    if (username_node && !secret->username.empty()) {
      fields.push_back(Field(username_node, Kind::kUsername,
                             base::UTF16ToUTF8(secret->username),
                             /*saved=*/false));
    }
    if (password_node) {
      fields.push_back(Field(password_node, Kind::kPassword,
                             base::UTF16ToUTF8(secret->value.value()),
                             /*saved=*/false));
    }
    if (!secret->username.empty()) {
      result.Set("username", base::UTF16ToUTF8(secret->username));
    }
    if (!fields.empty()) {
      store_.Touch(ref);
      if (password_node) {
        filled_saved_.erase(key);
      }
      const std::string token = request.document_token;
      Put(std::move(context), token, origin, std::move(fields),
          std::move(result), std::move(done));
      return;
    }
  }
  content::WebContents* contents = context.contents.get();
  FindSavedLogins(
      contents, origin,
      base::BindOnce(&AgentSignIn::OnSavedLogins, weak_factory_.GetWeakPtr(),
                     std::move(context), std::move(request), origin,
                     std::move(done)));
}

void AgentSignIn::OnSavedLogins(Context context,
                                SecretRequest request,
                                url::Origin origin,
                                Done done,
                                std::vector<SavedLogin> logins) {
  if (!context.still_running.Run()) {
    return;
  }
  content::RenderFrameHost* frame = FrameOf(context, request.document_token);
  if (!frame || frame->GetLastCommittedOrigin() != origin) {
    std::move(done).Run(Failure("site_changed"));
    return;
  }
  // One of another domain is only ever offered on the card. With a user name
  // asked for, only its logins count.
  const std::u16string wanted = base::UTF8ToUTF16(request.username);
  std::vector<const SavedLogin*> direct;
  for (const SavedLogin& login : logins) {
    if (login.match != affiliations::MatchType::kGrouped &&
        (wanted.empty() || !request.account_id.empty() ||
         base::EqualsCaseInsensitiveASCII(login.username, wanted))) {
      direct.push_back(&login);
    }
  }
  const SiteKey key{context.program, context.shared_profile, SiteId(origin)};
  if (direct.empty()) {
    std::string ref;
    const Secret* typed = store_.FindPassword(
        context.program, context.shared_profile, origin, &ref, wanted);
    // There was one to use, and the site did not take it.
    const bool refused =
        typed ? IsRefused(key, typed->value.value())
              : wanted.empty() && refused_.contains(key);
    OpenForSignIn(std::move(context), std::move(request), origin,
                  std::move(logins), refused, std::move(done));
    return;
  }
  const SavedLogin* chosen = nullptr;
  if (!request.account_id.empty()) {
    const auto named = std::ranges::find(direct, request.account_id,
                                         &SavedLogin::id);
    chosen = named == direct.end() ? nullptr : *named;
  } else {
    if (const auto used = chosen_.find(key); used != chosen_.end()) {
      const auto named =
          std::ranges::find(direct, used->second, &SavedLogin::username);
      chosen = named == direct.end() ? nullptr : *named;
    }
    // The only one of the closest kind: saved for this page, then affiliated,
    // then the same site.
    for (auto match : {affiliations::MatchType::kExact,
                       affiliations::MatchType::kAffiliated,
                       affiliations::MatchType::kPSL}) {
      if (chosen) {
        break;
      }
      std::vector<const SavedLogin*> tier;
      std::ranges::copy_if(direct, std::back_inserter(tier),
                           [&](const SavedLogin* login) {
                             return login->match == match;
                           });
      if (tier.size() == 1) {
        chosen = tier.front();
      } else if (!tier.empty()) {
        break;
      }
    }
    if (!chosen && direct.size() == 1) {
      chosen = direct.front();
    }
  }
  if (!chosen) {
    base::ListValue accounts;
    for (const SavedLogin* login : direct) {
      base::DictValue account =
          base::DictValue()
              .Set("accountId", login->id)
              .Set("username", base::UTF16ToUTF8(login->username))
              .Set("savedFor", login->host);
      if (!login->last_used.is_null()) {
        account.Set("lastUsed",
                    login->last_used.InMillisecondsFSinceUnixEpoch());
      }
      accounts.Append(std::move(account));
    }
    Outcome outcome = Answered("choose_account");
    outcome.result.Set("accounts", std::move(accounts));
    std::move(done).Run(std::move(outcome));
    return;
  }

  const int32_t username_node = NodeOf(request, Kind::kUsername);
  const int32_t password_node = NodeOf(request, Kind::kPassword);
  content::WebContents* contents = context.contents.get();
  if (password_node && IsRefused(key, chosen->password.value())) {
    OpenForSignIn(std::move(context), std::move(request), origin,
                  std::move(logins), /*refused=*/true, std::move(done));
    return;
  }
  // Where the system asks who is there before it fills a saved password.
  if (password_node &&
      !unlocked_.contains({context.session_id, SiteId(origin)}) &&
      AsksWhoIsThere(contents)) {
    if (declined_.contains(
          {TaskKey(context.session_id, context.task_id), SiteId(origin)})) {
      std::move(done).Run(Answered("declined"));
      return;
    }
    if (card_.empty()) {
      std::move(done).Run(Answered("no_saved_login"));
      return;
    }
    for (const auto& [id, pending] : asks_) {
      if (pending->ask.state == SecretAsk::State::kOpen &&
          pending->session_id == context.session_id &&
          pending->ask.kind == SecretAsk::Kind::kUnlock &&
          IsSameSecretSite(pending->origin, origin)) {
        std::move(done).Run(Waiting(id));
        return;
      }
    }
    auto pending = std::make_unique<Pending>();
    pending->ask.kind = SecretAsk::Kind::kUnlock;
    pending->ask.username = chosen->username;
    pending->origin = origin;
    pending->document_token = request.document_token;
    pending->ask.reason = agent_control::SanitizeDisplayText(
        request.reason, kMaxReasonCharacters);
    Open(std::move(context), std::move(pending), {}, {}, std::move(done));
    return;
  }

  std::vector<mojom::AgentSecretFieldPtr> fields;
  if (username_node && !chosen->username.empty()) {
    fields.push_back(Field(username_node, Kind::kUsername,
                           base::UTF16ToUTF8(chosen->username),
                           /*saved=*/true));
  }
  if (password_node) {
    fields.push_back(Field(password_node, Kind::kPassword,
                           base::UTF16ToUTF8(chosen->password.value()),
                           /*saved=*/true));
  }
  if (fields.empty()) {
    OpenForSignIn(std::move(context), std::move(request), origin,
                  std::move(logins), /*refused=*/false, std::move(done));
    return;
  }
  base::DictValue result = base::DictValue()
                               .Set("status", "filled")
                               .Set("source", "saved")
                               .Set("savedFor", chosen->host);
  if (!chosen->username.empty()) {
    result.Set("username", base::UTF16ToUTF8(chosen->username));
    chosen_[key] = chosen->username;
  }
  if (password_node) {
    filled_saved_.insert(key);
  }
  const std::string token = request.document_token;
  Put(std::move(context), token, origin, std::move(fields), std::move(result),
      std::move(done));
}

void AgentSignIn::OpenForSignIn(Context context,
                                SecretRequest request,
                                url::Origin origin,
                                std::vector<SavedLogin> logins,
                                bool refused,
                                Done done) {
  if (declined_.contains(
          {TaskKey(context.session_id, context.task_id), SiteId(origin)})) {
    std::move(done).Run(Answered("declined"));
    return;
  }
  for (const auto& [id, pending] : asks_) {
    if (pending->ask.state == SecretAsk::State::kOpen &&
        pending->session_id == context.session_id &&
        pending->ask.kind != SecretAsk::Kind::kCode &&
        IsSameSecretSite(pending->origin, origin) &&
        (request.username.empty() ||
         base::EqualsCaseInsensitiveASCII(
             pending->ask.username, base::UTF8ToUTF16(request.username)))) {
      std::move(done).Run(Waiting(id));
      return;
    }
  }
  if (card_.empty()) {
    std::move(done).Run(Answered("no_saved_login"));
    return;
  }
  auto pending = std::make_unique<Pending>();
  // A page with only the username: the card takes the whole login, and the
  // browser keeps both parts for the next page.
  pending->ask.kind = NodeOf(request, Kind::kUsername)
                          ? SecretAsk::Kind::kLogin
                          : SecretAsk::Kind::kPassword;
  pending->origin = origin;
  pending->document_token = request.document_token;
  pending->ask.reason = agent_control::SanitizeDisplayText(
      request.reason, kMaxReasonCharacters);
  pending->from_sign_in = true;
  pending->ask.username = base::UTF8ToUTF16(request.username);
  pending->ask.refused = refused;
  pending->ask.saved_failed =
      refused && filled_saved_.contains({context.program,
                                         context.shared_profile,
                                         SiteId(origin)});
  std::vector<std::pair<int32_t, Kind>> fields;
  for (const SecretField& field : request.fields) {
    fields.emplace_back(field.node, field.kind);
  }
  Open(std::move(context), std::move(pending), std::move(fields),
       std::move(logins), std::move(done));
}

void AgentSignIn::Ask(Context context, SecretRequest request, Done done) {
  content::RenderFrameHost* frame = FrameOf(context, request.document_token);
  if (!frame) {
    std::move(done).Run(Failure("gone"));
    return;
  }
  const url::Origin origin = frame->GetLastCommittedOrigin();
  if (!IsSecureForSecrets(context.contents.get(), origin)) {
    std::move(done).Run(Failure("not_secure"));
    return;
  }
  const bool code = request.ask == SecretRequest::Ask::kCode;
  std::string ref;
  const bool typed =
      !code && !request.refused &&
      store_.FindPassword(context.program, context.shared_profile, origin,
                          &ref);
  auto pending = std::make_unique<Pending>();
  pending->ask.kind = code ? SecretAsk::Kind::kCode
                      : request.ask == SecretRequest::Ask::kLogin
                          ? SecretAsk::Kind::kLogin
                          : SecretAsk::Kind::kPassword;
  pending->origin = origin;
  pending->document_token = request.document_token;
  pending->replaces = request.replaces;
  pending->ask.reason = agent_control::SanitizeDisplayText(
      request.reason, kMaxReasonCharacters);
  pending->ask.refused = request.refused;
  pending->has_saved = typed;
  // Signing in does not fill that one again, whatever comes of the question.
  const SiteKey key{context.program, context.shared_profile, SiteId(origin)};
  if (const auto last = last_filled_.find(key);
      !code && request.refused && last != last_filled_.end() &&
      refused_[key].insert(last->second).second) {
    pending->refused_mark = last->second;
  }
  // Told apart in Open() from "no saved password".
  pending->ask.saved_failed =
      request.refused && filled_saved_.contains({context.program,
                                                 context.shared_profile,
                                                 SiteId(origin)});
  std::vector<std::pair<int32_t, Kind>> fields;
  for (const SecretField& field : request.fields) {
    fields.emplace_back(field.node, field.kind);
  }
  content::WebContents* contents = context.contents.get();
  auto open = base::BindOnce(
      [](base::WeakPtr<AgentSignIn> self, Context context,
         std::unique_ptr<Pending> pending,
         std::vector<std::pair<int32_t, Kind>> fields, url::Origin origin,
         bool refused, Done done, std::vector<SavedLogin> logins) {
        if (!self || !context.still_running.Run()) {
          return;
        }
        const bool code = pending->ask.kind == SecretAsk::Kind::kCode;
        if (!code && !refused &&
            std::ranges::any_of(logins, [](const SavedLogin& login) {
              return login.match != affiliations::MatchType::kGrouped;
            })) {
          pending->has_saved = true;
        }
        // Whether the fields are for a new password is known only after the
        // page was asked; without a card nothing is asked at all.
        if (pending->has_saved && self->card_.empty()) {
          std::move(done).Run(Answered("use_sign_in"));
          return;
        }
        if (self->declined_.contains(
                {TaskKey(context.session_id, context.task_id), SiteId(origin)})) {
          std::move(done).Run(Answered("declined"));
          return;
        }
        if (self->card_.empty()) {
          std::move(done).Run(Answered("no_card"));
          return;
        }
        self->Open(std::move(context), std::move(pending), std::move(fields),
                   std::move(logins), std::move(done));
      },
      weak_factory_.GetWeakPtr(), std::move(context), std::move(pending),
      std::move(fields), origin, request.refused, std::move(done));
  if (code) {
    std::move(open).Run({});
  } else {
    FindSavedLogins(contents, origin, std::move(open));
  }
}

void AgentSignIn::Open(Context context,
                       std::unique_ptr<Pending> pending,
                       std::vector<std::pair<int32_t, Kind>> fields,
                       std::vector<SavedLogin> logins,
                       Done done) {
  content::RenderFrameHost* frame = FrameOf(context, pending->document_token);
  if (!frame || frame->GetLastCommittedOrigin() != pending->origin) {
    std::move(done).Run(Failure("site_changed"));
    return;
  }
  std::vector<int32_t> nodes;
  for (const auto& [node, kind] : fields) {
    nodes.push_back(node);
  }
  AgentPage* page = AgentPage::FromWebContents(context.contents.get());
  page->InspectFields(
      frame, nodes,
      base::BindOnce(&AgentSignIn::OnFieldsInspected,
                     weak_factory_.GetWeakPtr(), std::move(context),
                     std::move(pending), std::move(fields), std::move(logins),
                     std::move(done)));
}

void AgentSignIn::OnFieldsInspected(
    Context context,
    std::unique_ptr<Pending> pending,
    std::vector<std::pair<int32_t, Kind>> fields,
    std::vector<SavedLogin> logins,
    Done done,
    std::vector<mojom::AgentFieldFactsPtr> facts) {
  if (!context.still_running.Run()) {
    return;
  }
  content::RenderFrameHost* frame = FrameOf(context, pending->document_token);
  if (!frame || frame->GetLastCommittedOrigin() != pending->origin) {
    std::move(done).Run(Failure("site_changed"));
    return;
  }
  if (facts.size() != fields.size()) {
    std::move(done).Run(Failure("gone"));
    return;
  }
  const url::Origin origin = pending->origin;
  SecretAsk& ask = pending->ask;
  size_t boxes = 0;
  size_t passwords_named = 0;
  size_t new_passwords = 0;
  for (size_t i = 0; i < facts.size(); ++i) {
    const mojom::AgentFieldFacts& field = *facts[i];
    const Kind kind = fields[i].second;
    std::string_view refused;
    if (!field.found) {
      refused = "wrong_field";
    } else if (!field.visible) {
      refused = "not_visible";
    } else if (!field.editable) {
      refused = "disabled";
    } else if (kind == Kind::kPassword && !field.password) {
      refused = field.was_password ? "shown_as_text" : "wrong_field";
    } else if (kind == Kind::kUsername &&
               (!field.text || field.was_password)) {
      refused = "wrong_field";
    } else if (kind == Kind::kCode && !field.text && !field.password) {
      refused = "wrong_field";
    }
    const GURL action(field.form_action);
    if (refused.empty() && origin.scheme() == url::kHttpsScheme &&
        action.SchemeIs(url::kHttpScheme)) {
      refused = "not_secure";
    }
    if (!refused.empty()) {
      std::move(done).Run(Failure(refused));
      return;
    }
    if (action.SchemeIsHTTPOrHTTPS() && action.host() != origin.host()) {
      ask.sends_to = base::UTF8ToUTF16(action.host());
    }
    boxes += field.max_length == 1;
    if (kind == Kind::kPassword) {
      ++passwords_named;
      new_passwords += field.new_password;
      ask.old_password |= field.old_beside_new;
    }
  }
  ask.new_password = new_passwords > 0;
  const SiteKey key{context.program, context.shared_profile, SiteId(origin)};
  if (ask.new_password && !pending->refused_mark.empty()) {
    // The site refused the new one, not the one in use.
    if (const auto marks = refused_.find(key); marks != refused_.end()) {
      marks->second.erase(pending->refused_mark);
      if (marks->second.empty()) {
        refused_.erase(marks);
      }
    }
  }
  // The old and the new one are two secrets: one value would go into both.
  if (ask.old_password && ask.new_password) {
    std::move(done).Run(Failure("wrong_field"));
    return;
  }
  if (pending->has_saved &&
      !(passwords_named && new_passwords == passwords_named)) {
    std::move(done).Run(Answered("use_sign_in"));
    return;
  }
  if (ask.kind == SecretAsk::Kind::kCode && fields.size() > 1) {
    if (boxes != fields.size()) {
      std::move(done).Run(Failure("wrong_field"));
      return;
    }
    ask.code_boxes = fields.size();
  }
  // One open question for a session and a site. The same question again takes
  // the fields of the page as they are now, so that what is half typed stays;
  // another one takes its place.
  Pending* open = nullptr;
  for (const auto& [id, other] : asks_) {
    if (other->ask.state == SecretAsk::State::kOpen &&
        other->session_id == context.session_id &&
        SiteId(other->origin) == SiteId(origin)) {
      open = other.get();
    }
  }
  if (open && open->ask.kind == ask.kind &&
      open->ask.code_boxes == ask.code_boxes &&
      open->ask.new_password == ask.new_password &&
      open->ask.old_password == ask.old_password &&
      open->ask.refused == ask.refused &&
      (ask.username.empty() ||
       base::EqualsCaseInsensitiveASCII(open->ask.username, ask.username))) {
    open->origin = origin;
    open->document_token = pending->document_token;
    open->fields = std::move(fields);
    open->replaces = pending->replaces;
    open->contents = context.contents;
    Watch(*open);
    std::move(done).Run(Waiting(open->ask.id));
    return;
  }
  if (!open && OpenAsks().size() >= kMaxOpenAsks) {
    std::move(done).Run(
        Answered(pending->from_sign_in ? "no_saved_login" : "no_card"));
    return;
  }

  if (open) {
    Settle(*open, SecretAsk::State::kWithdrawn);
  }
  content::WebContents* contents = context.contents.get();
  const bool passwords = ask.kind == SecretAsk::Kind::kLogin ||
                         ask.kind == SecretAsk::Kind::kPassword;
  std::array<uint8_t, 8> random;
  crypto::RandBytes(random);
  ask.id = base::StrCat({"ask-", base::HexEncodeLower(random)});
  ask.space_id = context.space_id;
  ask.task_name = context.task_name;
  ask.shared_profile = context.shared_profile;
  ask.profile_name = context.profile_name;
  ask.site = url_formatter::FormatOriginForSecurityDisplay(
      origin, url_formatter::SchemeDisplay::OMIT_CRYPTOGRAPHIC);
  if (const std::string domain =
          net::registry_controlled_domains::GetDomainAndRegistry(
              origin,
              net::registry_controlled_domains::INCLUDE_PRIVATE_REGISTRIES);
      origin.scheme() == url::kHttpsScheme && !domain.empty()) {
    ask.shared_domain = base::UTF8ToUTF16(domain);
  }
  ask.order = ++next_order_;
  ask.empty_profile = context.shared_profile.empty();
  for (const SavedLogin& login : logins) {
    if (login.match == affiliations::MatchType::kGrouped) {
      ask.other_logins.push_back(
          {login.id, base::UTF8ToUTF16(login.host), login.username});
      pending->others[login.id] = login;
    } else {
      ask.saved_usernames.push_back(login.username);
    }
  }
  if (passwords) {
    ask.no_saved_password = !ask.empty_profile && ask.saved_usernames.empty();
    ask.can_save = !ask.empty_profile && CanSaveLogin(contents, origin);
    if (const auto used = chosen_.find(key);
        used != chosen_.end() && ask.username.empty()) {
      ask.username = used->second;
    }
    // Asked again: what was to be saved did not work.
    wishes_.erase(key);
  }
  if (content::NavigationEntry* entry =
          contents->GetController().GetLastCommittedEntry()) {
    const url::Origin from = url::Origin::Create(entry->GetReferrer().url);
    if (from.host() != origin.host() && IsSameSecretSite(origin, from)) {
      ask.opened_from = url_formatter::FormatOriginForSecurityDisplay(
          from, url_formatter::SchemeDisplay::OMIT_CRYPTOGRAPHIC);
    }
  }
  const base::Time now = base::Time::Now();
  std::erase_if(declined_sites_, [&](const auto& entry) {
    return now - entry.second >= kSiteQuiet;
  });
  ask.later = now < quiet_until_ || declined_sites_.contains(SiteId(origin)) ||
              put_away_.contains({context.session_id, SiteId(origin)});

  pending->program = context.program;
  pending->session_id = context.session_id;
  pending->task_id = context.task_id;
  pending->contents = context.contents;
  pending->fields = std::move(fields);
  const std::string id = ask.id;
  Pending& stored = *(asks_[id] = std::move(pending));
  Watch(stored);

  // Facts that take a moment. The card shows them when they come.
  Profile* profile =
      Profile::FromBrowserContext(contents->GetBrowserContext());
  if (!stored.ask.empty_profile) {
    if (history::HistoryService* history =
            HistoryServiceFactory::GetForProfile(
                profile, ServiceAccessType::EXPLICIT_ACCESS)) {
      // Before today: the agent's own visit does not count.
      history->GetLastVisitToHost(
          origin.host(), base::Time(), now.LocalMidnight(),
          history::VisitQuery404sPolicy::kExclude404s,
          base::BindOnce(
              [](base::WeakPtr<AgentSignIn> self, std::string id,
                 history::HistoryLastVisitResult result) {
                if (self) {
                  self->OnNewSite(
                      id, result.success && result.last_visit.is_null());
                }
              },
              weak_factory_.GetWeakPtr(), id),
          &stored.tracker);
    }
  }
  if (passwords && !stored.ask.empty_profile) {
    FindPasswordsOfOtherSites(
        contents, origin,
        base::BindOnce(&AgentSignIn::OnOtherPasswords,
                       weak_factory_.GetWeakPtr(), id));
  }
  Changed();
  std::move(done).Run(Waiting(id));
}

void AgentSignIn::OnNewSite(const std::string& ask_id, bool new_site) {
  if (Pending* pending = FindOpen(ask_id); pending && new_site) {
    pending->ask.new_site = true;
    Changed();
  }
}

void AgentSignIn::OnOtherPasswords(const std::string& ask_id,
                                   std::vector<OtherSitePassword> passwords) {
  if (Pending* pending = FindOpen(ask_id)) {
    pending->other_passwords = std::move(passwords);
    Changed();
  }
}

void AgentSignIn::Fill(Context context, SecretRequest request, Done done) {
  content::RenderFrameHost* frame = FrameOf(context, request.document_token);
  if (!frame) {
    std::move(done).Run(Failure("gone"));
    return;
  }
  const url::Origin origin = frame->GetLastCommittedOrigin();
  const Secret* secret = store_.Find(request.secret_ref, context.program,
                                     context.shared_profile);
  if (!secret) {
    std::move(done).Run(Failure("secret_gone"));
    return;
  }
  if (!IsSameSecretSite(secret->origin, origin)) {
    std::move(done).Run(Failure("site_changed"));
    return;
  }
  if (!IsSecureForSecrets(context.contents.get(), origin)) {
    std::move(done).Run(Failure("not_secure"));
    return;
  }
  const bool code = secret->kind == Kind::kCode;
  for (const SecretField& field : request.fields) {
    if (code != (field.kind == Kind::kCode) ||
        (field.kind == Kind::kUsername && secret->username.empty())) {
      std::move(done).Run(Failure("wrong_field"));
      return;
    }
  }
  if (code) {
    // Only where the person was asked to send it, or where the page drew
    // those fields anew.
    if (secret->document_token != request.document_token) {
      std::move(done).Run(Failure("wrong_field"));
      return;
    }
    std::vector<int32_t> nodes;
    for (const SecretField& field : request.fields) {
      nodes.push_back(field.node);
    }
    const std::string value = base::UTF16ToUTF8(secret->value.value());
    if (nodes == secret->nodes) {
      FillCode(std::move(context), std::move(request), origin, value,
               std::move(done));
      return;
    }
    std::vector<int32_t> all = secret->nodes;
    const size_t asked = all.size();
    all.insert(all.end(), nodes.begin(), nodes.end());
    AgentPage* page = AgentPage::FromWebContents(context.contents.get());
    page->InspectFields(
        frame, all,
        base::BindOnce(
            [](base::WeakPtr<AgentSignIn> self, Context context,
               SecretRequest request, url::Origin origin, std::string value,
               size_t asked, Done done,
               std::vector<mojom::AgentFieldFactsPtr> facts) {
              if (!self || !context.still_running.Run()) {
                return;
              }
              const size_t now = request.fields.size();
              bool redrawn = facts.size() == asked + now;
              for (size_t i = 0; redrawn && i < asked; ++i) {
                redrawn = !facts[i]->found;
              }
              for (size_t i = asked; redrawn && i < facts.size(); ++i) {
                redrawn = now == 1 ? facts[i]->one_time_code
                                   : now == asked && facts[i]->max_length == 1;
              }
              if (!redrawn) {
                std::move(done).Run(Failure("wrong_field"));
                return;
              }
              self->FillCode(std::move(context), std::move(request), origin,
                             std::move(value), std::move(done));
            },
            weak_factory_.GetWeakPtr(), std::move(context), std::move(request),
            origin, value, asked, std::move(done)));
    return;
  }
  std::vector<mojom::AgentSecretFieldPtr> fields;
  for (const SecretField& field : request.fields) {
    fields.push_back(Field(
        field.node, field.kind,
        base::UTF16ToUTF8(field.kind == Kind::kUsername
                              ? secret->username
                              : secret->value.value()),
        /*saved=*/false));
  }
  store_.Touch(request.secret_ref);
  const std::string token = request.document_token;
  Put(std::move(context), token, origin, std::move(fields),
      base::DictValue().Set("status", "filled"), std::move(done));
}

void AgentSignIn::FillCode(Context context,
                           SecretRequest request,
                           url::Origin origin,
                           std::string value,
                           Done done) {
  std::vector<mojom::AgentSecretFieldPtr> fields;
  if (request.fields.size() == 1) {
    fields.push_back(Field(request.fields[0].node, Kind::kCode, value,
                           /*saved=*/false));
  } else {
    // One character into each box.
    const std::u16string characters = base::UTF8ToUTF16(value);
    if (characters.size() != request.fields.size()) {
      std::move(done).Run(Failure("wrong_field"));
      return;
    }
    for (size_t i = 0; i < request.fields.size(); ++i) {
      fields.push_back(Field(request.fields[i].node, Kind::kCode,
                             base::UTF16ToUTF8(characters.substr(i, 1)),
                             /*saved=*/false));
    }
  }
  // Once it has been in the page it is used up.
  Done used = base::BindOnce(
      [](base::WeakPtr<AgentSignIn> self, std::string ref, Done done,
         Outcome outcome) {
        if (self && (outcome.failure.empty() || outcome.input_sent)) {
          self->store_.Remove(ref);
        }
        std::move(done).Run(std::move(outcome));
      },
      weak_factory_.GetWeakPtr(), request.secret_ref, std::move(done));
  // The boxes hold one character each; the whole code is what pages repeat.
  if (context.contents) {
    SecretHideList::Get().Add(
        context.shared_profile.BaseName().AsUTF8Unsafe(),
        SecretHideList::SiteOfPage(context.contents.get()),
        value);
  }
  const std::string token = request.document_token;
  Put(std::move(context), token, origin, std::move(fields),
      base::DictValue().Set("status", "filled"), std::move(used));
}

void AgentSignIn::Put(Context context,
                      const std::string& document_token,
                      const url::Origin& origin,
                      std::vector<mojom::AgentSecretFieldPtr> fields,
                      base::DictValue result,
                      Done done) {
  if (!context.still_running.Run()) {
    return;
  }
  content::RenderFrameHost* frame = FrameOf(context, document_token);
  if (!frame || frame->GetLastCommittedOrigin() != origin) {
    std::move(done).Run(Failure("site_changed"));
    return;
  }
  content::WebContents* contents = context.contents.get();
  std::set<std::string> tried;
  base::ListValue kinds;
  const std::string profile =
      context.shared_profile.BaseName().AsUTF8Unsafe();
  const std::string site = SecretHideList::SiteOfPage(contents);
  // The values counted here, to be taken back if the page never gets them.
  std::vector<password_manager::PasswordString> counted;
  auto uncount = [](AgentSignIn* self, const base::FilePath& shared_profile,
                    const url::Origin& origin,
                    const std::vector<password_manager::PasswordString>& all) {
    for (const password_manager::PasswordString& value : all) {
      self->store_.UncountTry(shared_profile, origin, value);
    }
  };
  for (const mojom::AgentSecretFieldPtr& field : fields) {
    kinds.Append(KindName(field->kind));
    if (field->kind == Kind::kUsername) {
      continue;
    }
    // Before the value is in the page, so that nothing can read it from there.
    SecretHideList::Get().Add(profile, site, field->value);
    if (field->kind == Kind::kPassword && tried.insert(field->value).second) {
      password_manager::PasswordString value(base::UTF8ToUTF16(field->value));
      if (!store_.CountTry(context.shared_profile, origin, value)) {
        uncount(this, context.shared_profile, origin, counted);
        std::move(done).Run(Failure("too_many_tries"));
        return;
      }
      counted.push_back(std::move(value));
    }
  }
  result.Set("fields", std::move(kinds));
  const SiteKey key{context.program, context.shared_profile, SiteId(origin)};
  // What goes into password fields, for the save wish and a later "refused".
  std::set<int32_t> password_nodes;
  std::string hash;
  bool of_wish = false;
  const auto wanted = wishes_.find(key);
  for (const mojom::AgentSecretFieldPtr& field : fields) {
    if (field->kind != Kind::kPassword) {
      continue;
    }
    const std::u16string value = base::UTF8ToUTF16(field->value);
    password_nodes.insert(field->node_id);
    hash = HashPassword(value);
    of_wish |=
        wanted != wishes_.end() && wanted->second.password.value() == value;
  }
  context.will_input.Run();
  std::vector<password_manager::PasswordString> values = counted;
  auto take_back =
      base::BindOnce(uncount, base::Unretained(this), context.shared_profile,
                     origin, std::move(counted));
  AgentPage::FromWebContents(contents)->FillSecrets(
      frame, document_token, std::move(fields),
      base::BindOnce(
          [](base::WeakPtr<AgentSignIn> self, SiteKey key,
             base::WeakPtr<content::WebContents> contents,
             base::OnceClosure take_back, base::DictValue result, Done done,
             std::string document_token, std::set<int32_t> password_nodes,
             std::string hash, bool of_wish, url::Origin origin,
             std::vector<password_manager::PasswordString> values,
             const std::string& failure, bool input_sent) {
            if (!failure.empty()) {
              if (self && !input_sent) {
                std::move(take_back).Run();
              }
              std::move(done).Run(Failure(failure, input_sent));
              return;
            }
            if (self && !password_nodes.empty()) {
              self->last_filled_[key] = hash;
              // Filled again here: what was there before did not sign in.
              std::erase_if(self->attempts_, [&](const Attempt& attempt) {
                return attempt.contents.get() == contents.get();
              });
              for (password_manager::PasswordString& value : values) {
                Attempt attempt;
                attempt.key = key;
                attempt.origin = origin;
                attempt.value = std::move(value);
                attempt.contents = contents;
                self->attempts_.push_back(std::move(attempt));
              }
              if (self->attempts_.size() > kMaxAttempts) {
                self->attempts_.erase(self->attempts_.begin());
              }
              if (const auto wish = self->wishes_.find(key);
                  wish != self->wishes_.end()) {
                SaveWish& saving = wish->second;
                if (of_wish) {
                  saving.filled = true;
                  saving.sent = false;
                  saving.contents = contents;
                  saving.document_token = document_token;
                  saving.nodes = password_nodes;
                } else if (saving.document_token != document_token ||
                           std::ranges::any_of(
                               password_nodes, [&](int32_t node) {
                                 return saving.nodes.contains(node);
                               })) {
                  // Another password went where this one was to be sent from.
                  saving.filled = false;
                  saving.sent = false;
                }
              }
            }
            Outcome outcome;
            outcome.result = std::move(result);
            outcome.input_sent = true;
            std::move(done).Run(std::move(outcome));
          },
          weak_factory_.GetWeakPtr(), key, context.contents,
          std::move(take_back), std::move(result), std::move(done),
          document_token, std::move(password_nodes), std::move(hash),
          of_wish, origin, std::move(values)));
}

std::optional<AgentSignIn::Outcome> AgentSignIn::Status(
    const std::string& program,
    const std::string& ask_id) const {
  const Pending* pending = Find(ask_id);
  if (!pending || pending->program != program) {
    return std::nullopt;
  }
  switch (pending->ask.state) {
    case SecretAsk::State::kOpen:
      return Answered("waiting");
    case SecretAsk::State::kGiven: {
      Outcome outcome = Answered("given");
      if (!pending->secret_ref.empty()) {
        outcome.result.Set("secretRef", pending->secret_ref);
      }
      if (!pending->ask.username.empty()) {
        outcome.result.Set("username",
                           base::UTF16ToUTF8(pending->ask.username));
      }
      return outcome;
    }
    case SecretAsk::State::kDeclined:
      return Answered("declined");
    case SecretAsk::State::kCancelled:
      return Answered("cancelled");
    case SecretAsk::State::kWithdrawn:
      return Answered("withdrawn");
    case SecretAsk::State::kSiteChanged:
      return Failure("site_changed");
  }
}

void AgentSignIn::Withdraw(const std::string& program,
                           const std::string& ask_id) {
  if (Pending* pending = FindOpen(ask_id);
      pending && pending->program == program) {
    Settle(*pending, SecretAsk::State::kWithdrawn);
  }
}

AgentSignIn::Attempt::Attempt() = default;
AgentSignIn::Attempt::Attempt(Attempt&&) = default;
AgentSignIn::Attempt& AgentSignIn::Attempt::operator=(Attempt&&) = default;
AgentSignIn::Attempt::~Attempt() = default;

void AgentSignIn::SignedIn(content::WebContents* contents) {
  std::erase_if(attempts_, [&](const Attempt& attempt) {
    if (attempt.contents.get() != contents || !attempt.sent) {
      return false;
    }
    store_.ForgetTries(std::get<1>(attempt.key), attempt.origin,
                       attempt.value);
    return true;
  });
}

void AgentSignIn::OnClosedItself(content::WebContents* contents) {
  SignedIn(contents);
}

void AgentSignIn::OnLeftByAgent(content::WebContents* contents) {
  std::erase_if(attempts_, [&](const Attempt& attempt) {
    return attempt.contents.get() == contents;
  });
}

void AgentSignIn::OnInput(content::WebContents* contents) {
  for (Attempt& attempt : attempts_) {
    attempt.sent |= attempt.contents.get() == contents;
  }
  for (auto& [key, wish] : wishes_) {
    if (wish.filled && wish.contents.get() == contents) {
      wish.sent = true;
    }
  }
}

void AgentSignIn::OnLook(const std::string& program,
                         const base::FilePath& shared_profile,
                         content::WebContents* contents,
                         bool has_password_field) {
  if (has_password_field || !contents) {
    return;
  }
  SignedIn(contents);
  if (wishes_.empty()) {
    return;
  }
  const url::Origin origin =
      contents->GetPrimaryMainFrame()->GetLastCommittedOrigin();
  const auto wish =
      wishes_.find({program, shared_profile, SiteId(origin)});
  // Only the tab it was sent from shows what came of it.
  if (wish == wishes_.end() || !wish->second.sent ||
      wish->second.contents.get() != contents) {
    return;
  }
  if (!wish->second.secret_ref.empty()) {
    store_.Prove(wish->second.secret_ref);
  }
  if (wish->second.save && CanSaveLogin(contents, wish->second.origin)) {
    SaveLogin(contents, wish->second.origin, wish->second.username,
              wish->second.password);
  }
  wishes_.erase(wish);
}

void AgentSignIn::OnTakeOver(const std::string& session_id) {
  for (auto& [id, pending] : asks_) {
    if (pending->session_id == session_id &&
        pending->ask.state == SecretAsk::State::kOpen) {
      Settle(*pending, SecretAsk::State::kCancelled);
    }
  }
}

void AgentSignIn::OnSessionEnded(const std::string& session_id,
                                 const std::string& program,
                                 const base::FilePath& shared_profile,
                                 bool stopped) {
  const size_t erased = std::erase_if(asks_, [&](const auto& entry) {
    return entry.second->session_id == session_id;
  });
  std::erase_if(unlocked_, [&](const auto& entry) {
    return entry.first == session_id;
  });
  std::erase_if(put_away_, [&](const auto& entry) {
    return entry.first == session_id;
  });
  if (stopped) {
    store_.DropProgram(program, shared_profile);
    const auto theirs = [&](const SiteKey& key) {
      return std::get<0>(key) == program && std::get<1>(key) == shared_profile;
    };
    std::erase_if(wishes_,
                  [&](const auto& entry) { return theirs(entry.first); });
    std::erase_if(attempts_, [&](const Attempt& attempt) {
      return theirs(attempt.key);
    });
    std::erase_if(chosen_,
                  [&](const auto& entry) { return theirs(entry.first); });
    std::erase_if(last_filled_,
                  [&](const auto& entry) { return theirs(entry.first); });
    std::erase_if(refused_,
                  [&](const auto& entry) { return theirs(entry.first); });
  }
  if (erased) {
    Changed();
  }
}

void AgentSignIn::DropProfile(const base::FilePath& shared_profile) {
  store_.DropProfile(shared_profile);
  std::erase_if(wishes_, [&](const auto& entry) {
    return std::get<1>(entry.first) == shared_profile;
  });
  std::erase_if(attempts_, [&](const Attempt& attempt) {
    return std::get<1>(attempt.key) == shared_profile;
  });
  std::erase_if(chosen_, [&](const auto& entry) {
    return std::get<1>(entry.first) == shared_profile;
  });
  std::erase_if(last_filled_, [&](const auto& entry) {
    return std::get<1>(entry.first) == shared_profile;
  });
  std::erase_if(refused_, [&](const auto& entry) {
    return std::get<1>(entry.first) == shared_profile;
  });
  if (std::erase_if(asks_, [&](const auto& entry) {
        return entry.second->ask.shared_profile == shared_profile;
      })) {
    Changed();
  }
}

void AgentSignIn::DropAll() {
  store_.Clear();
  wishes_.clear();
  attempts_.clear();
  chosen_.clear();
  unlocked_.clear();
  last_filled_.clear();
  refused_.clear();
  put_away_.clear();
  if (!asks_.empty()) {
    asks_.clear();
    Changed();
  }
}

base::CallbackListSubscription AgentSignIn::AttachCard(
    base::RepeatingClosure changed) {
  return card_.Add(std::move(changed));
}

base::CallbackListSubscription AgentSignIn::RegisterOnChanged(
    base::RepeatingClosure changed) {
  return changed_.Add(std::move(changed));
}

std::vector<const SecretAsk*> AgentSignIn::OpenAsks() const {
  std::vector<const SecretAsk*> open;
  for (const auto& [id, pending] : asks_) {
    if (pending->ask.state == SecretAsk::State::kOpen) {
      open.push_back(&pending->ask);
    }
  }
  std::ranges::sort(open, {}, &SecretAsk::order);
  return open;
}

const SecretAsk* AgentSignIn::CurrentAsk() const {
  if (const Pending* pending = FindOpen(brought_up_);
      pending && !pending->ask.later) {
    return &pending->ask;
  }
  for (const SecretAsk* ask : OpenAsks()) {
    if (!ask->later) {
      return ask;
    }
  }
  return nullptr;
}

void AgentSignIn::Answer(const std::string& ask_id,
                         const std::u16string& username,
                         const std::u16string& password,
                         bool save) {
  Pending* pending = FindOpen(ask_id);
  if (!pending || pending->ask.kind == SecretAsk::Kind::kUnlock) {
    return;
  }
  SecretAsk& ask = pending->ask;
  const bool code = ask.kind == SecretAsk::Kind::kCode;
  std::u16string value = password;
  if (code) {
    // "493 817" is typed as it is read.
    base::RemoveChars(value, base::kWhitespaceUTF16, &value);
  }
  if (value.empty()) {
    return;
  }
  Secret secret;
  secret.program = pending->program;
  secret.profile = ask.shared_profile;
  secret.origin = pending->origin;
  secret.kind = code ? Kind::kCode : Kind::kPassword;
  secret.value = password_manager::PasswordString(std::u16string(value));
  if (code) {
    secret.document_token = pending->document_token;
    for (const auto& [node, kind] : pending->fields) {
      secret.nodes.push_back(node);
    }
  } else {
    if (ask.kind == SecretAsk::Kind::kLogin && !username.empty()) {
      ask.username = username;
    }
    secret.username = ask.username;
    const SiteKey key{pending->program, ask.shared_profile,
                      SiteId(pending->origin)};
    if (!ask.username.empty()) {
      chosen_[key] = ask.username;
    }
    filled_saved_.erase(key);
    // The person has spoken: what they give now is used.
    refused_.erase(key);
    secret.unproven = ask.new_password;
    const bool saving = save && ask.can_save;
    if (saving || ask.new_password) {
      SaveWish& wish = wishes_[key];
      wish = SaveWish();
      wish.origin = pending->origin;
      wish.username = ask.username;
      wish.password = secret.value;
      wish.save = saving;
    }
  }
  if (store_.Find(pending->replaces, pending->program, ask.shared_profile)) {
    store_.Remove(pending->replaces);
  }
  const bool unproven = secret.unproven;
  pending->secret_ref = store_.Add(std::move(secret));
  if (unproven) {
    wishes_[{pending->program, ask.shared_profile, SiteId(pending->origin)}]
        .secret_ref = pending->secret_ref;
  }
  put_away_.erase({pending->session_id, SiteId(pending->origin)});
  // The person answers: they are not being pestered.
  refusals_.clear();
  quiet_until_ = base::Time();
  Settle(*pending, SecretAsk::State::kGiven);
}

void AgentSignIn::UseOtherLogin(const std::string& ask_id,
                                const std::string& login_id) {
  Pending* pending = FindOpen(ask_id);
  if (!pending) {
    return;
  }
  const auto found = pending->others.find(login_id);
  if (found == pending->others.end()) {
    return;
  }
  const std::u16string username = found->second.username;
  const password_manager::PasswordString password = found->second.password;
  // A saved password like any other: the same question of who is there.
  if (pending->contents &&
      !unlocked_.contains({pending->session_id, SiteId(pending->origin)}) &&
      AsksWhoIsThere(pending->contents.get())) {
    if (pending->authenticator) {
      return;
    }
    pending->authenticator = MakeAuthenticator(pending->contents.get());
    if (pending->authenticator) {
      pending->authenticator->AuthenticateWithMessage(
          base::StrCat({u"use your saved password for ", pending->ask.site}),
          base::BindOnce(&AgentSignIn::OnUnlockedOther,
                         weak_factory_.GetWeakPtr(), ask_id, username,
                         password));
    }
    return;
  }
  pending->ask.username = username;
  Answer(ask_id, username, password.value(), /*save=*/false);
}

void AgentSignIn::OnUnlockedOther(
    const std::string& ask_id,
    const std::u16string& username,
    const password_manager::PasswordString& password,
    bool unlocked) {
  Pending* pending = FindOpen(ask_id);
  if (!pending) {
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
      FROM_HERE, std::move(pending->authenticator));
  if (unlocked) {
    pending->ask.username = username;
    Answer(ask_id, username, password.value(), /*save=*/false);
  }
}

bool AgentSignIn::AsksWhoIsThere(content::WebContents* contents) const {
  if (authenticator_factory_) {
    return !!authenticator_factory_.Run(contents);
  }
  auto* client = ChromePasswordManagerClient::FromWebContents(contents);
  if (!client) {
    return false;
  }
  auto checker = client->GetDeviceAuthAvailabilityChecker();
  return client->IsReauthBeforeFillingRequired(checker.get());
}

std::unique_ptr<device_reauth::DeviceAuthenticator>
AgentSignIn::MakeAuthenticator(content::WebContents* contents) const {
  if (authenticator_factory_) {
    return authenticator_factory_.Run(contents);
  }
  auto* client = ChromePasswordManagerClient::FromWebContents(contents);
  return client ? client->GetDeviceAuthenticator() : nullptr;
}

void AgentSignIn::Unlock(const std::string& ask_id) {
  Pending* pending = FindOpen(ask_id);
  if (!pending || pending->ask.kind != SecretAsk::Kind::kUnlock ||
      pending->authenticator || !pending->contents) {
    return;
  }
  pending->authenticator = MakeAuthenticator(pending->contents.get());
  if (!pending->authenticator) {
    return;
  }
  pending->authenticator->AuthenticateWithMessage(
      base::StrCat({u"use your saved password for ", pending->ask.site}),
      base::BindOnce(&AgentSignIn::OnUnlocked, weak_factory_.GetWeakPtr(),
                     ask_id));
}

void AgentSignIn::OnUnlocked(const std::string& ask_id, bool unlocked) {
  Pending* pending = FindOpen(ask_id);
  if (!pending) {
    return;
  }
  // Not from inside the authenticator, which is what calls.
  base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
      FROM_HERE, std::move(pending->authenticator));
  if (unlocked) {
    unlocked_.insert({pending->session_id, SiteId(pending->origin)});
    Settle(*pending, SecretAsk::State::kGiven);
  }
}

bool AgentSignIn::ClosedByPerson(const std::string& ask_id) const {
  const Pending* pending = Find(ask_id);
  if (!pending) {
    return false;
  }
  if (pending->ask.state == SecretAsk::State::kOpen) {
    const SecretAsk* current = CurrentAsk();
    return pending->ask.later || (current && current->id != ask_id);
  }
  return pending->ask.state == SecretAsk::State::kGiven ||
         pending->ask.state == SecretAsk::State::kDeclined;
}

void AgentSignIn::AddOtherLoginForTesting(const std::string& ask_id,
                                          const std::string& login_id,
                                          const std::u16string& username,
                                          const std::u16string& password) {
  if (Pending* pending = FindOpen(ask_id)) {
    SavedLogin login;
    login.username = username;
    login.password =
        password_manager::PasswordString(std::u16string(password));
    pending->others[login_id] = std::move(login);
  }
}

void AgentSignIn::Decline(const std::string& ask_id) {
  Pending* pending = FindOpen(ask_id);
  if (!pending) {
    return;
  }
  const std::string site = SiteId(pending->origin);
  declined_.insert({TaskKey(pending->session_id, pending->task_id), site});
  const base::Time now = base::Time::Now();
  declined_sites_[site] = now;
  refusals_.push_back(now);
  while (now - refusals_.front() >= kQuiet) {
    refusals_.pop_front();
  }
  if (refusals_.size() >= 2) {
    quiet_until_ = now + kQuiet;
  }
  Settle(*pending, SecretAsk::State::kDeclined);
}

void AgentSignIn::PutAway(const std::string& ask_id) {
  if (Pending* pending = FindOpen(ask_id)) {
    pending->ask.later = true;
    put_away_.insert({pending->session_id, SiteId(pending->origin)});
    Changed();
  }
}

void AgentSignIn::BringUp(const std::string& ask_id) {
  if (Pending* pending = FindOpen(ask_id)) {
    pending->ask.later = false;
    put_away_.erase({pending->session_id, SiteId(pending->origin)});
    brought_up_ = ask_id;
    Changed();
  }
}

bool AgentSignIn::TakeAnnouncement(const std::string& ask_id) {
  Pending* pending = FindOpen(ask_id);
  if (!pending || pending->announced) {
    return false;
  }
  pending->announced = true;
  return true;
}

std::u16string AgentSignIn::SavedElsewhere(
    const std::string& ask_id,
    const std::u16string& password) const {
  const Pending* pending = FindOpen(ask_id);
  if (!pending || password.empty()) {
    return std::u16string();
  }
  const std::string hash = HashPassword(password);
  for (const OtherSitePassword& other : pending->other_passwords) {
    if (other.hash == hash) {
      return base::UTF8ToUTF16(other.host);
    }
  }
  return std::u16string();
}

void AgentSignIn::SetAuthenticatorForTesting(AuthenticatorFactory factory) {
  authenticator_factory_ = std::move(factory);
}

AgentSignIn::Pending* AgentSignIn::Find(const std::string& ask_id) const {
  const auto found = asks_.find(ask_id);
  return found == asks_.end() ? nullptr : found->second.get();
}

AgentSignIn::Pending* AgentSignIn::FindOpen(const std::string& ask_id) const {
  Pending* pending = Find(ask_id);
  return pending && pending->ask.state == SecretAsk::State::kOpen ? pending
                                                                  : nullptr;
}

void AgentSignIn::Settle(Pending& pending, SecretAsk::State state) {
  pending.ask.state = state;
  // Not at once: the watcher may be what calls.
  if (pending.watcher) {
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(pending.watcher));
  }
  pending.tracker.TryCancelAll();
  pending.others.clear();
  pending.other_passwords.clear();
  Changed();
}

bool AgentSignIn::IsRefused(const SiteKey& key,
                            const std::u16string& password) const {
  const auto found = refused_.find(key);
  return found != refused_.end() &&
         found->second.contains(HashPassword(password));
}

void AgentSignIn::Watch(Pending& pending) {
  if (!pending.contents) {
    return;
  }
  // Not at once: the watcher may be what calls.
  if (pending.watcher) {
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(pending.watcher));
  }
  pending.watcher = std::make_unique<PageWatcher>(
      pending.contents.get(), pending.origin,
      pending.ask.kind == SecretAsk::Kind::kCode ? pending.document_token
                                                 : std::string(),
      base::BindRepeating(&AgentSignIn::OnPageLeft, weak_factory_.GetWeakPtr(),
                          pending.ask.id));
}

void AgentSignIn::OnPageLeft(const std::string& ask_id, bool closed) {
  if (Pending* pending = FindOpen(ask_id)) {
    Settle(*pending, closed ? SecretAsk::State::kWithdrawn
                            : SecretAsk::State::kSiteChanged);
  }
}

void AgentSignIn::Changed() {
  card_.Notify();
  changed_.Notify();
}

}  // namespace cloud_chrome::local_agent
