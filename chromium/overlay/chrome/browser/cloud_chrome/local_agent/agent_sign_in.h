// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SIGN_IN_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SIGN_IN_H_

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "base/callback_list.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secret_store.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_protocol.h"
#include "url/origin.h"

namespace content {
class RenderFrameHost;
class WebContents;
}

namespace device_reauth {
class DeviceAuthenticator;
}

namespace cloud_chrome::local_agent {

struct OtherSitePassword;
struct SavedLogin;

// What the person is asked for, as the secure card shows it. Everything in it
// is the browser's own; `reason` alone is the agent's and untrusted.
struct SecretAsk {
  enum class Kind {
    // Email or username and password.
    kLogin,
    // The password alone.
    kPassword,
    kCode,
    // No field: a button that asks the system to unlock a saved password.
    kUnlock,
  };
  enum class State {
    kOpen,
    kGiven,
    kDeclined,
    // The person took over.
    kCancelled,
    // The agent withdrew it, or its session ended.
    kWithdrawn,
    // The page went to another site.
    kSiteChanged,
  };
  // A login saved for another domain of the same company, offered above the
  // fields.
  struct OtherLogin {
    std::string id;
    std::u16string host;
    std::u16string username;
  };

  SecretAsk();
  SecretAsk(const SecretAsk&);
  SecretAsk& operator=(const SecretAsk&);
  ~SecretAsk();

  std::string id;
  Kind kind = Kind::kPassword;
  State state = State::kOpen;
  // Put away, or one that may only light the dot: no card until brought back.
  bool later = false;
  // The agent's Space, its task and the person's profile it is in. Empty
  // profile: a temporary one.
  std::string space_id;
  std::u16string task_name;
  base::FilePath shared_profile;
  std::u16string profile_name;
  // The site, as the address bar would show it. Never cut it.
  std::u16string site;
  // The site has subdomains the browser fills on too: then this is the domain
  // they share, else empty.
  std::u16string shared_domain;
  // "The agent says".
  std::u16string reason;
  // Filled in beforehand, when known.
  std::u16string username;
  // For kCode: how many one-character boxes the page has; 1 for one field.
  int code_boxes = 1;
  // What the page's fields are marked as, for their labels.
  bool new_password = false;
  bool old_password = false;
  // The agent says the site did not accept the last one.
  bool refused = false;

  // True facts, each shown as a line when set.
  bool no_saved_password = false;
  bool empty_profile = false;
  bool new_site = false;
  // The form sends to another host than the page's.
  std::u16string sends_to;
  bool saved_failed = false;
  std::u16string opened_from;

  std::vector<OtherLogin> other_logins;
  // Whether to show the save tick, empty at first; and the usernames saved for
  // the site, for which it reads "Replace the saved password".
  bool can_save = false;
  std::vector<std::u16string> saved_usernames;

  // Oldest first.
  uint64_t order = 0;
};

// Signing in for agents: saved logins, the references to what the person typed
// and the questions to them. It outlives the sessions. UI thread.
class AgentSignIn {
 public:
  // Who asks, on which tab.
  struct Context {
    Context();
    Context(const Context&);
    Context& operator=(const Context&);
    ~Context();

    std::string session_id;
    std::string program;
    std::string space_id;
    std::string task_id;
    std::u16string task_name;
    base::FilePath shared_profile;
    std::u16string profile_name;
    base::WeakPtr<content::WebContents> contents;
    // The command is still the one running, and the switch still on.
    base::RepeatingCallback<bool()> still_running;
    // Called right before the page gets input.
    base::RepeatingClosure will_input;
  };

  // A command's outcome: `result` of its receipt, or the reason it is refused.
  struct Outcome {
    Outcome();
    Outcome(Outcome&&);
    Outcome& operator=(Outcome&&);
    ~Outcome();

    base::DictValue result;
    std::string failure;
    bool input_sent = false;
  };
  using Done = base::OnceCallback<void(Outcome)>;

  using AuthenticatorFactory = base::RepeatingCallback<
      std::unique_ptr<device_reauth::DeviceAuthenticator>(
          content::WebContents*)>;

  // Open questions of all agents together. One session has one for each site.
  static constexpr size_t kMaxOpenAsks = 6;
  // After two refusals within this, new questions only light the dot for it.
  static constexpr base::TimeDelta kQuiet = base::Minutes(10);
  // And for this long after a refusal, those for the same site.
  static constexpr base::TimeDelta kSiteQuiet = base::Minutes(30);

  AgentSignIn();
  AgentSignIn(const AgentSignIn&) = delete;
  AgentSignIn& operator=(const AgentSignIn&) = delete;
  ~AgentSignIn();

  // The commands. `request` has its nodes in the document `document_token`,
  // which is the tab's.
  void SignIn(Context context, SecretRequest request, Done done);
  void Ask(Context context, SecretRequest request, Done done);
  void Fill(Context context, SecretRequest request, Done done);
  // secret.get. Nullopt when this program has no such question.
  std::optional<Outcome> Status(const std::string& program,
                                const std::string& ask_id) const;
  void Withdraw(const std::string& program, const std::string& ask_id);

  // A click or key reached a tab: what was filled there may have been sent.
  void OnInput(content::WebContents* contents);
  // A look at a tab. A login to be saved is saved when the page shows no
  // password field any more.
  void OnLook(const std::string& program,
              const base::FilePath& shared_profile,
              content::WebContents* contents,
              bool has_password_field);

  void OnTakeOver(const std::string& session_id);
  // `stopped`: the person pressed Stop, which drops the program's references.
  // The tab closed itself, as a sign-in pop-up does when it is done.
  void OnClosedItself(content::WebContents* contents);
  // The agent sent the tab elsewhere: what was filled there shows nothing now.
  void OnLeftByAgent(content::WebContents* contents);
  void OnSessionEnded(const std::string& session_id,
                      const std::string& program,
                      const base::FilePath& shared_profile,
                      bool stopped);
  // The switch went off, or the profile is locked or gone.
  void DropProfile(const base::FilePath& shared_profile);
  void DropAll();

  // For the secure card. While one is attached, questions are asked; `changed`
  // runs whenever what OpenAsks() or CurrentAsk() give changes.
  [[nodiscard]] base::CallbackListSubscription AttachCard(
      base::RepeatingClosure changed);
  // Runs when a question changes, without counting as a card.
  [[nodiscard]] base::CallbackListSubscription RegisterOnChanged(
      base::RepeatingClosure changed);
  // The unanswered questions, oldest first, those put away among them.
  std::vector<const SecretAsk*> OpenAsks() const;
  // The one the card shows now: the one brought up, else the oldest that is not
  // put away. Null when there is none.
  const SecretAsk* CurrentAsk() const;
  // The person's answer. For kCode, `password` is the code. `save`: the tick.
  void Answer(const std::string& ask_id,
              const std::u16string& username,
              const std::u16string& password,
              bool save);
  // "Use the password saved for other.example".
  void UseOtherLogin(const std::string& ask_id, const std::string& login_id);
  // "Unlock", for kUnlock: asks the system.
  void Unlock(const std::string& ask_id);
  // Whether the person is why the card for this question goes: they filled it
  // in, said no, put it away or chose another one.
  bool ClosedByPerson(const std::string& ask_id) const;
  // "Don't sign in".
  void Decline(const std::string& ask_id);
  // x or Escape: later.
  void PutAway(const std::string& ask_id);
  // "Type it", and "1 more waiting".
  void BringUp(const std::string& ask_id);
  // True once per question: screen readers hear it once, whatever window says
  // it.
  bool TakeAnnouncement(const std::string& ask_id);
  // The host of another site this profile has `password` saved for, empty when
  // there is none. To be asked while it is typed.
  std::u16string SavedElsewhere(const std::string& ask_id,
                                const std::u16string& password) const;

  void SetAuthenticatorForTesting(AuthenticatorFactory factory);
  SecretStore& store_for_testing() { return store_; }
  // A grouped login, which tests have no affiliations for.
  void AddOtherLoginForTesting(const std::string& ask_id,
                               const std::string& login_id,
                               const std::u16string& username,
                               const std::u16string& password);

 private:
  struct Pending;
  struct Login;
  // Program, profile, and the site of an origin.
  using SiteKey = std::tuple<std::string, base::FilePath, std::string>;

  // A password put into a page, until it is seen to have signed in. Only one
  // that was not counts against the limit on tries.
  struct Attempt {
    Attempt();
    Attempt(Attempt&&);
    Attempt& operator=(Attempt&&);
    ~Attempt();

    SiteKey key;
    url::Origin origin;
    password_manager::PasswordString value;
    base::WeakPtr<content::WebContents> contents;
    bool sent = false;
  };
  static constexpr size_t kMaxAttempts = 32;
  // The tab's sent passwords signed in.
  void SignedIn(content::WebContents* contents);

  struct SaveWish {
    url::Origin origin;
    std::u16string username;
    password_manager::PasswordString password;
    // The tick. Without it the wish is only to see whether the site takes a
    // new password.
    bool save = false;
    // The reference to prove, for a new password.
    std::string secret_ref;
    // The tab and document it was filled in, and the fields.
    base::WeakPtr<content::WebContents> contents;
    std::string document_token;
    std::set<int32_t> nodes;
    // It went into a password field, and the page had input since.
    bool filled = false;
    bool sent = false;
  };

  void OnSavedLogins(Context context,
                     SecretRequest request,
                     url::Origin origin,
                     Done done,
                     std::vector<SavedLogin> logins);
  // `refused`: a password the site did not take would have been used.
  void OpenForSignIn(Context context,
                     SecretRequest request,
                     url::Origin origin,
                     std::vector<SavedLogin> logins,
                     bool refused,
                     Done done);
  bool IsRefused(const SiteKey& key, const std::u16string& password) const;
  // Whether the system asks who is there before a saved password is filled.
  bool AsksWhoIsThere(content::WebContents* contents) const;
  std::unique_ptr<device_reauth::DeviceAuthenticator> MakeAuthenticator(
      content::WebContents* contents) const;
  void OnUnlockedOther(const std::string& ask_id,
                       const std::u16string& username,
                       const password_manager::PasswordString& password,
                       bool unlocked);
  // Puts `fields` into the page, after listing what must be hidden.
  void Put(Context context,
           const std::string& document_token,
           const url::Origin& origin,
           std::vector<mojom::AgentSecretFieldPtr> fields,
           base::DictValue result,
           Done done);
  // Looks at the fields, then opens the question.
  void Open(Context context,
            std::unique_ptr<Pending> pending,
            std::vector<std::pair<int32_t, mojom::AgentSecretKind>> fields,
            std::vector<SavedLogin> logins,
            Done done);
  void OnFieldsInspected(
      Context context,
      std::unique_ptr<Pending> pending,
      std::vector<std::pair<int32_t, mojom::AgentSecretKind>> fields,
      std::vector<SavedLogin> logins,
      Done done,
      std::vector<mojom::AgentFieldFactsPtr> facts);
  void FillCode(Context context,
                SecretRequest request,
                url::Origin origin,
                std::string value,
                Done done);
  void OnUnlocked(const std::string& ask_id, bool unlocked);
  void OnNewSite(const std::string& ask_id, bool new_site);
  void OnOtherPasswords(const std::string& ask_id,
                        std::vector<OtherSitePassword> passwords);

  Pending* Find(const std::string& ask_id) const;
  Pending* FindOpen(const std::string& ask_id) const;
  // Follows the page of an open question.
  void Watch(Pending& pending);
  // Ends an open question.
  void Settle(Pending& pending, SecretAsk::State state);
  void OnPageLeft(const std::string& ask_id, bool closed);
  void Changed();

  SecretStore store_;
  std::map<std::string, std::unique_ptr<Pending>> asks_;
  // The account this agent used last on a site.
  std::map<SiteKey, std::u16string> chosen_;
  // The password it filled last on a site was a saved one.
  std::set<SiteKey> filled_saved_;
  // The hash of the password filled last on a site, and those the agent says
  // the site refused: signing in never fills one of those again.
  std::map<SiteKey, std::string> last_filled_;
  std::map<SiteKey, std::set<std::string>> refused_;
  // Session and site whose question the person put away.
  std::set<std::pair<std::string, std::string>> put_away_;
  // Task and site the person said no to.
  std::set<std::pair<std::string, std::string>> declined_;
  // Session and site whose saved password the person unlocked.
  std::set<std::pair<std::string, std::string>> unlocked_;
  std::map<std::string, base::Time> declined_sites_;
  std::deque<base::Time> refusals_;
  base::Time quiet_until_;
  std::map<SiteKey, SaveWish> wishes_;
  std::vector<Attempt> attempts_;
  std::string brought_up_;
  uint64_t next_order_ = 0;
  AuthenticatorFactory authenticator_factory_;
  base::RepeatingClosureList card_;
  base::RepeatingClosureList changed_;
  base::WeakPtrFactory<AgentSignIn> weak_factory_{this};
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SIGN_IN_H_
