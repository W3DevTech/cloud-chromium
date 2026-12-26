// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service.h"

#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/strings/strcat.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_session.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_sessions.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_targets.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_delegate.h"
#include "third_party/blink/public/mojom/window_features/window_features.mojom.h"
#include "ui/base/window_open_disposition.h"

namespace cloud_chrome::cloud_tabs {
namespace {

// An unseen binding's page is closed after this long.
constexpr base::TimeDelta kForgottenAfter = base::Hours(24);
// Tabs the pages of one computer may open here in a minute.
constexpr size_t kMaxOpenedPerMinute = 30;

void ClosePage(Profile* profile,
               const std::string& machine_id,
               const std::string& page_id) {
  if (CloudSession* session = CloudSessions::Get(machine_id, profile)) {
    session->ClosePage(page_id);
  }
}

}  // namespace

// static
void CloudTabService::RegisterProfilePrefs(PrefRegistrySimple* registry) {
  registry->RegisterDictionaryPref(kBindingsPref);
}

// static
base::TimeDelta& CloudTabService::release_delay() {
  static base::TimeDelta delay = base::Seconds(60);
  return delay;
}

CloudTabService::CloudTabService(Profile* profile) : profile_(profile) {
  prefs_.Init(profile->GetPrefs());
  prefs_.Add(prefs::kCloudChromeBrowsingEnabled,
             base::BindRepeating(&CloudTabService::OnCloudBrowsingChanged,
                                 base::Unretained(this)));
  if (auto* account = account::CloudAccountService::Get()) {
    subject_ = account->subject_id();
    account_.Observe(account);
  }
  if (auto* registry = machines::MachineRegistry::Get()) {
    registry_.Observe(registry);
  }
}

CloudTabService::~CloudTabService() = default;

void CloudTabService::Shutdown() {
  account_.Reset();
  registry_.Reset();
  prefs_.RemoveAll();
  released_.clear();
  weak_factory_.InvalidateWeakPtrs();
}

base::WeakPtr<CloudTabService> CloudTabService::AsWeakPtr() {
  return weak_factory_.GetWeakPtr();
}

void CloudTabService::MoveTab(content::WebContents* contents,
                              CloudTabHelper::MoveCallback callback) {
  CloudTabHelper::CreateForWebContents(contents);
  CloudTabHelper* helper = CloudTabHelper::FromWebContents(contents);
  const std::string& machine_id = helper->machine_id();
  if (!CloudTabHelper::CanMove(profile_, contents->GetLastCommittedURL(),
                               machine_id)) {
    const std::string name = MachineName(machine_id);
    std::move(callback).Run(
        name.empty()
            ? "This page cannot be opened in the cloud."
            : base::StrCat({"This page cannot be opened on ", name, "."}));
    return;
  }
  helper->Move(std::move(callback));
}

void CloudTabService::CancelMove(content::WebContents* contents) {
  if (auto* helper = CloudTabHelper::FromWebContents(contents)) {
    helper->CancelMove();
  }
}

void CloudTabService::Claim(const std::string& id, CloudTabHelper* helper) {
  owners_[id] = helper->weak_ptr();
}

bool CloudTabService::IsOwnedByAnother(const std::string& id,
                                       const CloudTabHelper* helper) const {
  auto it = owners_.find(id);
  return it != owners_.end() && it->second && it->second.get() != helper;
}

void CloudTabService::Remember(const std::string& id,
                               CloudTabHelper* helper,
                               const CloudTabBinding& binding) {
  Claim(id, helper);
  released_.erase(id);
  base::DictValue entry =
      base::DictValue()
          .Set("spaceId", binding.space_id)
          .Set("pageId", binding.page_id)
          .Set("lastUrl", binding.last_url.spec())
          .Set("lastSeen", base::Time::Now().InSecondsFSinceUnixEpoch());
  if (binding.machine_id != kHostedMachineId) {
    entry.Set("machineId", binding.machine_id);
  }
  ScopedDictPrefUpdate update(profile_->GetPrefs(), kBindingsPref);
  update->Set(id, std::move(entry));
}

std::optional<CloudTabBinding> CloudTabService::GetBinding(
    const std::string& id) const {
  const base::DictValue* entry =
      profile_->GetPrefs()->GetDict(kBindingsPref).FindDict(id);
  const std::string* space = entry ? entry->FindString("spaceId") : nullptr;
  const std::string* page = entry ? entry->FindString("pageId") : nullptr;
  const std::string* url = entry ? entry->FindString("lastUrl") : nullptr;
  if (!space || !page || !url) {
    return std::nullopt;
  }
  const std::string* machine = entry->FindString("machineId");
  return CloudTabBinding{*space, *page, GURL(*url),
                         machine ? *machine : kHostedMachineId};
}

void CloudTabService::Release(const std::string& id, CloudTabHelper* helper) {
  if (IsOwnedByAnother(id, helper)) {
    return;
  }
  owners_.erase(id);
  if (!GetBinding(id)) {
    return;
  }
  auto timer = std::make_unique<base::OneShotTimer>();
  timer->Start(FROM_HERE, release_delay(),
               base::BindOnce(&CloudTabService::CloseReleased,
                              base::Unretained(this), id));
  released_[id] = std::move(timer);
}

bool CloudTabService::Retain(const std::string& id, CloudTabHelper* helper) {
  released_.erase(id);
  if (!GetBinding(id)) {
    return false;
  }
  Claim(id, helper);
  return true;
}

bool CloudTabService::TakeReleased(const std::string& id) {
  return released_.erase(id) > 0;
}

void CloudTabService::CloseReleased(const std::string& id) {
  if (std::optional<CloudTabBinding> binding = GetBinding(id)) {
    ClosePage(profile_, binding->machine_id, binding->page_id);
  }
  Forget(id);
}

void CloudTabService::Forget(const std::string& id) {
  released_.erase(id);
  owners_.erase(id);
  ScopedDictPrefUpdate(profile_->GetPrefs(), kBindingsPref)->Remove(id);
}

void CloudTabService::Sweep() {
  const double now = base::Time::Now().InSecondsFSinceUnixEpoch();
  std::vector<std::string> stale;
  {
    ScopedDictPrefUpdate update(profile_->GetPrefs(), kBindingsPref);
    for (auto [id, value] : *update) {
      base::DictValue* entry = value.GetIfDict();
      if (!entry) {
        continue;
      }
      auto owner = owners_.find(id);
      if (owner != owners_.end() && owner->second) {
        entry->Set("lastSeen", now);
      } else if (now - entry->FindDouble("lastSeen").value_or(0) >
                 kForgottenAfter.InSecondsF()) {
        stale.push_back(id);
      }
    }
  }
  std::erase_if(owners_, [](const auto& owner) { return !owner.second; });
  for (const std::string& id : stale) {
    // The computer and the Space: every computer names its Space alike.
    if (std::optional<CloudTabBinding> binding = GetBinding(id)) {
      // Null for a computer that is no longer paired.
      CloudSession* session =
          CloudSessions::Get(binding->machine_id, profile_);
      if (session) {
        // Not connected yet, so it cannot be told whether this is its page.
        // Kept for a later sweep, or the page would stay open there.
        if (session->space_id().empty()) {
          continue;
        }
        if (binding->space_id == session->space_id()) {
          session->ClosePage(binding->page_id);
        }
      }
    }
    Forget(id);
  }
}

void CloudTabService::OpenChild(base::WeakPtr<content::WebContents> opener,
                                const std::string& machine_id,
                                const std::string& page_id,
                                const GURL& url,
                                bool foreground) {
  const base::TimeTicks now = base::TimeTicks::Now();
  std::vector<base::TimeTicks>& recent = opened_[machine_id];
  std::erase_if(recent, [now](base::TimeTicks time) {
    return now - time >= base::Minutes(1);
  });
  if (!opener || !opener->GetDelegate() ||
      !IsMachineAllowed(profile_, machine_id) ||
      recent.size() >= kMaxOpenedPerMinute) {
    ClosePage(profile_, machine_id, page_id);
    return;
  }
  recent.push_back(now);
  std::unique_ptr<content::WebContents> contents =
      content::WebContents::Create(
          content::WebContents::CreateParams(profile_));
  content::WebContents* child = contents.get();
  CloudTabHelper::CreateForWebContents(child);
  // On the same computer as the page that opened it.
  CloudTabHelper::FromWebContents(child)->set_machine_id(machine_id);
  const base::WeakPtr<content::WebContents> added = child->GetWeakPtr();
  opener->GetDelegate()->AddNewContents(
      opener.get(), std::move(contents), url,
      foreground ? WindowOpenDisposition::kNewForegroundTab
                 : WindowOpenDisposition::kNewBackgroundTab,
      blink::mojom::WindowFeatures(), /*user_gesture=*/true,
      /*was_blocked=*/nullptr);
  if (!added) {
    ClosePage(profile_, machine_id, page_id);
    return;
  }
  CloudTabHelper::FromWebContents(child)->Adopt(page_id, url);
}

void CloudTabService::OnCloudAccountChanged() {
  auto* account = account::CloudAccountService::Get();
  const std::string subject = account ? account->subject_id() : std::string();
  const bool changed = !subject_.empty() && subject != subject_;
  subject_ = subject;
  if (!changed) {
    return;
  }
  // The other account has its own sandbox. Own computers have no account.
  if (CloudSession* session =
          CloudSessions::Get(kHostedMachineId, profile_)) {
    session->Reset();
  }
  ForgetBindingsOf(kHostedMachineId);
  DisconnectHosted("The CloudChromium account changed.");
}

void CloudTabService::OnCloudBrowsingChanged() {
  if (!IsCloudBrowsingEnabled(profile_)) {
    DisconnectHosted("Cloud browsing is turned off.");
  }
}

void CloudTabService::OnMachineRegistryDestroyed() {
  registry_.Reset();
}

void CloudTabService::OnMachineRemoved(const std::string& id) {
  // Its tabs hear of it themselves.
  ForgetBindingsOf(id);
}

void CloudTabService::ForgetBindingsOf(const std::string& machine_id) {
  std::vector<std::string> gone;
  for (const auto [id, value] : profile_->GetPrefs()->GetDict(kBindingsPref)) {
    const std::optional<CloudTabBinding> binding = GetBinding(id);
    if (binding && binding->machine_id == machine_id) {
      gone.push_back(id);
    }
  }
  for (const std::string& id : gone) {
    released_.erase(id);
    ScopedDictPrefUpdate(profile_->GetPrefs(), kBindingsPref)->Remove(id);
  }
}

void CloudTabService::DisconnectHosted(const std::string& reason) {
  std::vector<base::WeakPtr<CloudTabHelper>> helpers;
  for (auto& [id, helper] : owners_) {
    helpers.push_back(helper);
  }
  for (auto& helper : helpers) {
    if (helper && helper->machine_id() == kHostedMachineId) {
      helper->Disconnect(reason);
    }
  }
}

}  // namespace cloud_chrome::cloud_tabs
