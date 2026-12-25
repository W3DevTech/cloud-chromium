// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/onboarding/space_setup.h"

#include <utility>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_host.h"
#include "chrome/browser/cloud_chrome/onboarding/profile_choices.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/prefs/session_startup_pref.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_factory.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/mojom/themes.mojom.h"

namespace cloud_chrome::onboarding {

namespace mojom = cloud_chrome_onboarding::mojom;

namespace {

// {template: {space_id, profile_dir, own_sign_ins}}.
constexpr char kSpacesPref[] = "cloud_chrome.onboarding.spaces";

struct Template {
  mojom::SpaceTemplate id;
  const char* key;
  const char16_t* name;
  // The strong colour of the mockup.
  SkColor color;
};

constexpr Template kTemplates[] = {
    {mojom::SpaceTemplate::kPersonal, "personal", u"Personal",
     SkColorSetRGB(0x2f, 0x5b, 0xd3)},
    {mojom::SpaceTemplate::kWork, "work", u"Work",
     SkColorSetRGB(0x1f, 0x6b, 0x45)},
    {mojom::SpaceTemplate::kStudy, "study", u"Study",
     SkColorSetRGB(0x8a, 0x5a, 0x10)},
    {mojom::SpaceTemplate::kSideProject, "side_project", u"Side project",
     SkColorSetRGB(0x5a, 0x41, 0xa8)},
};

const Template& TemplateFor(mojom::SpaceTemplate id) {
  return base::span(kTemplates)[static_cast<size_t>(id)];
}

spaces::SpaceBrowserService* SpaceService() {
  return g_browser_process->GetFeatures()->space_browser_service();
}

PrefService* LocalState() {
  return g_browser_process->local_state();
}

Profile* LoadedProfile(const base::FilePath& path) {
  return path.empty()
             ? nullptr
             : g_browser_process->profile_manager()->GetProfileByPath(path);
}

// Saved Spaces only come back after a quit when their profile reopens its last
// session. A choice made by the person or a policy is never replaced.
void ReopenLastSession(Profile* profile) {
  if (profile && SessionStartupPref::TypeIsDefault(profile->GetPrefs())) {
    SessionStartupPref::SetStartupPref(
        profile, SessionStartupPref(SessionStartupPref::LAST));
  }
}

}  // namespace

struct SpaceSetup::Run {
  std::vector<mojom::SpaceRequestPtr> requests;
  size_t index = 0;
  std::vector<mojom::SpaceResultPtr> results;
  base::WeakPtr<BrowserWindowInterface> window;
  base::FilePath page_profile_path;
  // The page's profile outlives its window while shared Spaces are made.
  std::unique_ptr<ScopedProfileKeepAlive> keep_alive;
  ResultsCallback callback;
};

// static
SpaceSetup* SpaceSetup::Get() {
  static base::NoDestructor<SpaceSetup> setup;
  return setup.get();
}

// static
void SpaceSetup::RegisterLocalStatePrefs(PrefRegistrySimple* registry) {
  registry->RegisterDictionaryPref(kSpacesPref);
}

SpaceSetup::SpaceSetup() = default;
SpaceSetup::~SpaceSetup() = default;

void SpaceSetup::SetWindowCreatorForTesting(WindowCreator creator) {
  window_creator_ = std::move(creator);
}

std::optional<SpaceSetup::Record> SpaceSetup::Load(
    mojom::SpaceTemplate id) const {
  const base::DictValue* entry =
      LocalState()->GetDict(kSpacesPref).FindDict(TemplateFor(id).key);
  if (!entry) {
    return std::nullopt;
  }
  Record record;
  if (const std::string* space_id = entry->FindString("space_id")) {
    record.space_id = *space_id;
  }
  const std::string* dir = entry->FindString("profile_dir");
  if (dir && !dir->empty()) {
    const base::FilePath name = base::FilePath::FromUTF8Unsafe(*dir);
    // Only a directory directly inside the user data dir.
    if (name == name.BaseName() && !name.ReferencesParent()) {
      record.profile_path =
          g_browser_process->profile_manager()->user_data_dir().Append(name);
    }
  }
  record.own_sign_ins = entry->FindBool("own_sign_ins").value_or(false);
  return record;
}

void SpaceSetup::Save(mojom::SpaceTemplate id, const Record& record) {
  ScopedDictPrefUpdate update(LocalState(), kSpacesPref);
  update->Set(
      TemplateFor(id).key,
      base::DictValue()
          .Set("space_id", record.space_id)
          .Set("profile_dir", record.profile_path.BaseName().AsUTF8Unsafe())
          .Set("own_sign_ins", record.own_sign_ins));
}

// static
bool SpaceSetup::IsLive(const Record& record) {
  if (record.space_id.empty()) {
    return false;
  }
  // An onboarding brought back after a restart shows before the last session
  // does: its Spaces are on their way back.
  OnboardingHost* host = OnboardingHost::Get();
  return (host && host->session_deferred()) ||
         SpaceService()->registry()->Find(record.space_id);
}

std::vector<mojom::CreatedSpacePtr> SpaceSetup::GetCreatedSpaces() const {
  std::vector<mojom::CreatedSpacePtr> created;
  for (const Template& entry : kTemplates) {
    const std::optional<Record> record = Load(entry.id);
    if (record && IsLive(*record)) {
      created.push_back(
          mojom::CreatedSpace::New(entry.id, record->own_sign_ins));
    }
  }
  return created;
}

std::vector<Profile*> SpaceSetup::GetCreatedProfiles() const {
  std::vector<Profile*> profiles;
  for (const Template& entry : kTemplates) {
    const std::optional<Record> record = Load(entry.id);
    if (record && record->own_sign_ins) {
      if (Profile* profile = LoadedProfile(record->profile_path)) {
        profiles.push_back(profile);
      }
    }
  }
  return profiles;
}

void SpaceSetup::CreateSpaces(BrowserWindowInterface* window,
                              Profile* page_profile,
                              std::vector<mojom::SpaceRequestPtr> requests,
                              ResultsCallback callback) {
  if (run_) {
    std::vector<mojom::SpaceResultPtr> busy;
    for (const mojom::SpaceRequestPtr& request : requests) {
      busy.push_back(mojom::SpaceResult::New(request->template_id,
                                             mojom::SpaceResultCode::kBusy));
    }
    std::move(callback).Run(std::move(busy));
    return;
  }
  run_ = std::make_unique<Run>();
  run_->requests = std::move(requests);
  if (window) {
    run_->window = window->GetWeakPtr();
  }
  run_->page_profile_path = page_profile->GetPath();
  run_->keep_alive = ScopedProfileKeepAlive::TryAcquire(
      page_profile, ProfileKeepAliveOrigin::kCloudChromeSpace);
  run_->callback = std::move(callback);
  Next();
}

void SpaceSetup::Next() {
  if (run_->index >= run_->requests.size()) {
    Finish();
    return;
  }
  const mojom::SpaceRequest& request = *run_->requests[run_->index];
  const mojom::SpaceTemplate id = request.template_id;
  const std::optional<Record> record = Load(id);
  if (record && IsLive(*record)) {
    Report(mojom::SpaceResultCode::kAlreadyCreated);
    return;
  }

  Profile* page_profile = LoadedProfile(run_->page_profile_path);
  BrowserWindowInterface* window = run_->window.get();
  spaces::SpaceWindowSwitcher* switcher = SpaceService()->window_switcher();
  // The first chosen Space is the window the person is in, unless that window
  // already has a name or stands for another template.
  if (run_->index == 0 && !request.own_sign_ins && window &&
      switcher->IsSpace(window) && window->GetProfile() == page_profile &&
      !switcher->HasName(window)) {
    const std::optional<std::string> space_id =
        SpaceService()->GetSpaceForWindow(window);
    bool recorded = false;
    for (const Template& entry : kTemplates) {
      const std::optional<Record> other = Load(entry.id);
      recorded |= other && space_id && other->space_id == *space_id;
    }
    if (space_id && !recorded) {
      switcher->SetName(window, TemplateFor(id).name);
      Save(id, {*space_id, page_profile->GetPath(), false});
      Report(mojom::SpaceResultCode::kCreated);
      return;
    }
  }

  if (!request.own_sign_ins) {
    CreateWindowIn(page_profile);
    return;
  }
  CreateOwnProfileSpace();
}

void SpaceSetup::CreateOwnProfileSpace() {
  const mojom::SpaceTemplate id = run_->requests[run_->index]->template_id;
  ProfileManager* manager = g_browser_process->profile_manager();
  const std::optional<Record> record = Load(id);
  // A retry, or a Space that was closed: its profile is used again.
  if (record && record->own_sign_ins && !record->profile_path.empty() &&
      manager->GetProfileAttributesStorage().GetProfileAttributesWithPath(
          record->profile_path)) {
    manager->LoadProfileByPath(
        record->profile_path, /*incognito=*/false,
        base::BindOnce(&SpaceSetup::CreateWindowIn,
                       weak_factory_.GetWeakPtr()));
    return;
  }
  ProfileManager::CreateMultiProfileAsync(
      TemplateFor(id).name,
      manager->GetProfileAttributesStorage().ChooseAvatarIconIndexForNewProfile(),
      /*is_hidden=*/false,
      base::BindOnce(&SpaceSetup::OnProfileCreated,
                     weak_factory_.GetWeakPtr()));
}

void SpaceSetup::OnProfileCreated(Profile* profile) {
  if (profile) {
    const mojom::SpaceTemplate id = run_->requests[run_->index]->template_id;
    // Recorded before a window is opened, so a retry cannot make a second one.
    // On disk at once: after a crash it would be the only trace of the profile.
    Save(id, {std::string(), profile->GetPath(), true});
    LocalState()->CommitPendingWrite();
    ThemeServiceFactory::GetForProfile(profile)
        ->SetUserColorAndBrowserColorVariant(
            TemplateFor(id).color,
            ui::mojom::BrowserColorVariant::kTonalSpot);
  }
  CreateWindowIn(profile);
}

void SpaceSetup::CreateWindowIn(Profile* profile) {
  if (!profile) {
    Report(mojom::SpaceResultCode::kFailed);
    return;
  }
  Profile* page_profile = LoadedProfile(run_->page_profile_path);
  if (page_profile && page_profile != profile) {
    ProfileChoices::Get()->CopyTo(page_profile, profile);
  }
  auto done = base::BindOnce(&SpaceSetup::OnWindowCreated,
                             weak_factory_.GetWeakPtr());
  if (window_creator_) {
    window_creator_.Run(profile, std::move(done));
    return;
  }
  // Behind the onboarding window a new Space stays hidden until that closes.
  SpaceService()->window_switcher()->CreateSpace(
      profile, std::move(done), {.show = !OnboardingHost::Get()});
}

void SpaceSetup::OnWindowCreated(BrowserWindowInterface* window) {
  const std::optional<std::string> space_id =
      window ? SpaceService()->GetSpaceForWindow(window) : std::nullopt;
  if (!space_id) {
    Report(mojom::SpaceResultCode::kFailed);
    return;
  }
  const mojom::SpaceRequest& request = *run_->requests[run_->index];
  SpaceService()->window_switcher()->SetName(
      window, TemplateFor(request.template_id).name);
  Save(request.template_id,
       {*space_id, window->GetProfile()->GetPath(), request.own_sign_ins});
  Report(mojom::SpaceResultCode::kCreated);
}

void SpaceSetup::Report(mojom::SpaceResultCode code) {
  run_->results.push_back(mojom::SpaceResult::New(
      run_->requests[run_->index]->template_id, code));
  ++run_->index;
  Next();
}

void SpaceSetup::Finish() {
  std::unique_ptr<Run> run = std::move(run_);
  for (const mojom::SpaceResultPtr& result : run->results) {
    if (result->code == mojom::SpaceResultCode::kFailed) {
      continue;
    }
    if (const std::optional<Record> record = Load(result->template_id)) {
      ReopenLastSession(LoadedProfile(record->profile_path));
    }
  }
  LocalState()->CommitPendingWrite();
  // Each new window was shown in turn; go back to the one with the page.
  spaces::SpaceWindowSwitcher* switcher = SpaceService()->window_switcher();
  if (BrowserWindowInterface* window = run->window.get();
      !OnboardingHost::Get() && window && switcher->IsSpace(window)) {
    switcher->SwitchTo(window);
  }
  std::move(run->callback).Run(std::move(run->results));
}

}  // namespace cloud_chrome::onboarding
