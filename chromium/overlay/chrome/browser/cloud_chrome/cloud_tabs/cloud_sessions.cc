// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_sessions.h"

#include <vector>

#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/uuid.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/launcher_credentials.h"
#include "chrome/browser/cloud_chrome/machines/paired_credentials.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/profiles/profile_colors_util.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "third_party/skia/include/core/SkColor.h"

namespace cloud_chrome::cloud_tabs {
namespace {

// What own computers know this profile by.
constexpr char kProfileIdPref[] = "cloud_chrome.machine_profile_id";

// The pairing of one machine, looked up each time: pairing it again replaces
// its credentials, and removing it takes them away.
class PairedSource : public machines::CredentialSource {
 public:
  PairedSource(machines::MachineRegistry* registry, const std::string& id)
      : registry_(registry), id_(id) {}

  void Get(Callback callback) override {
    if (machines::PairedCredentials* paired = registry_->CredentialsFor(id_)) {
      paired->Get(std::move(callback));
      return;
    }
    machines::Credentials credentials;
    credentials.error = "That computer was removed from this browser.";
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(std::move(callback), std::move(credentials)));
  }

  scoped_refptr<network::SharedURLLoaderFactory> loader_factory() override {
    machines::PairedCredentials* paired = registry_->CredentialsFor(id_);
    return paired ? paired->transport()->loader_factory() : nullptr;
  }

  network::mojom::NetworkContext* network_context() override {
    machines::PairedCredentials* paired = registry_->CredentialsFor(id_);
    return paired ? paired->transport()->network_context() : nullptr;
  }

  bool IsCurrent(const std::string& bearer) override {
    machines::PairedCredentials* paired = registry_->CredentialsFor(id_);
    return paired && paired->IsCurrent(bearer);
  }

  void Refused(const std::string& bearer) override {
    if (machines::PairedCredentials* paired = registry_->CredentialsFor(id_)) {
      paired->Refused(bearer);
    }
  }

  double NowMs() override {
    machines::PairedCredentials* paired = registry_->CredentialsFor(id_);
    return paired ? paired->NowMs() : CredentialSource::NowMs();
  }

  void RefreshClock() override {
    if (machines::PairedCredentials* paired = registry_->CredentialsFor(id_)) {
      paired->RefreshClock();
    }
  }

  std::string name() override {
    const auto machine = registry_->Find(id_);
    return machine ? machine->name : std::string();
  }

  std::string NoAnswerText() override {
    machines::PairedCredentials* paired = registry_->CredentialsFor(id_);
    return paired ? paired->NoAnswerText() : std::string();
  }

  void Completed(int net_error) override {
    if (machines::PairedCredentials* paired = registry_->CredentialsFor(id_)) {
      paired->transport()->Completed(net_error);
    }
  }

  std::optional<base::ScopedClosureRunner> HoldLongPoll() override {
    machines::PairedCredentials* paired = registry_->CredentialsFor(id_);
    return paired ? paired->HoldLongPoll() : std::nullopt;
  }

 private:
  const raw_ptr<machines::MachineRegistry> registry_;
  const std::string id_;
};

MachineProfile ReadProfile(Profile* profile) {
  MachineProfile result;
  PrefService* prefs = profile->GetPrefs();
  result.id = prefs->GetString(kProfileIdPref);
  if (!base::Uuid::ParseLowercase(result.id).is_valid()) {
    result.id = base::Uuid::GenerateRandomV4().AsLowercaseString();
    prefs->SetString(kProfileIdPref, result.id);
  }
  result.name = "CloudChromium";
  result.color = "#5F6368";
  if (ProfileManager* manager = g_browser_process->profile_manager()) {
    if (ProfileAttributesEntry* entry =
            manager->GetProfileAttributesStorage().GetProfileAttributesWithPath(
                profile->GetPath())) {
      const std::string name = base::UTF16ToUTF8(entry->GetLocalProfileName());
      if (!name.empty()) {
        result.name = name;
      }
      const SkColor color =
          entry->GetProfileThemeColors().profile_highlight_color;
      result.color = base::StringPrintf("#%02X%02X%02X", SkColorGetR(color),
                                        SkColorGetG(color), SkColorGetB(color));
    }
  }
  return result;
}

}  // namespace

CloudSessions::CloudSessions(machines::MachineRegistry* registry)
    : registry_(registry),
      hosted_(std::make_unique<CloudSession>(
          std::make_unique<LauncherCredentials>(),
          std::nullopt)) {
  observation_.Observe(registry);
}

CloudSessions::~CloudSessions() = default;

// static
CloudSession* CloudSessions::Get(const std::string& machine_id,
                                 Profile* profile) {
  if (!g_browser_process || !g_browser_process->GetFeatures() ||
      !g_browser_process->GetFeatures()->cloud_sessions()) {
    return nullptr;
  }
  return g_browser_process->GetFeatures()->cloud_sessions()->GetFor(machine_id,
                                                                    profile);
}

// static
void CloudSessions::RegisterProfilePrefs(PrefRegistrySimple* registry) {
  registry->RegisterStringPref(kProfileIdPref, std::string());
}

CloudSession* CloudSessions::GetFor(const std::string& machine_id,
                                    Profile* profile) {
  if (machine_id == kHostedMachineId) {
    return hosted_.get();
  }
  if (!profile || profile->IsOffTheRecord() || profile->IsGuestSession() ||
      !registry_->Find(machine_id)) {
    return nullptr;
  }
  MachineProfile machine_profile = ReadProfile(profile);
  std::unique_ptr<CloudSession>& session =
      own_[{machine_id, machine_profile.id}];
  if (!session) {
    session = std::make_unique<CloudSession>(
        std::make_unique<PairedSource>(registry_, machine_id),
        std::move(machine_profile));
  }
  return session.get();
}

void CloudSessions::OnMachinePaired(const std::string& id) {
  for (auto& [key, session] : own_) {
    if (key.first == id) {
      session->Reset();
    }
  }
}

void CloudSessions::OnMachineRemoved(const std::string& id) {
  std::vector<std::unique_ptr<CloudSession>> removed;
  for (auto it = own_.begin(); it != own_.end();) {
    if (it->first.first == id) {
      removed.push_back(std::move(it->second));
      it = own_.erase(it);
    } else {
      ++it;
    }
  }
  // Later: the machine may be removed from inside one of its callbacks.
  for (std::unique_ptr<CloudSession>& session : removed) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](std::unique_ptr<CloudSession> session) {
              session->Close("That computer was removed from this browser.");
              base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
                  FROM_HERE, std::move(session));
            },
            std::move(session)));
  }
}

}  // namespace cloud_chrome::cloud_tabs
