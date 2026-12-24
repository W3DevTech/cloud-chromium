// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/onboarding/onboarding_actions_impl.h"

#include <set>
#include <utility>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_browser.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_service.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_host.h"
#include "chrome/browser/cloud_chrome/onboarding/profile_choices.h"
#include "chrome/browser/cloud_chrome/onboarding/space_setup.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/default_browser/default_browser_controller.h"
#include "chrome/browser/default_browser/default_browser_manager.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/importer/external_process_importer_host.h"
#include "chrome/browser/importer/importer_list.h"
#include "chrome/browser/importer/profile_writer.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sync/sync_service_factory.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/select_file_policy/chrome_select_file_policy.h"
#include "chrome/browser/ui/startup/default_browser_prompt/default_browser_prompt_manager.h"
#include "chrome/browser/ui/startup/default_browser_prompt/default_browser_prompt_prefs.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_service.h"
#include "components/sync/base/user_selectable_type.h"
#include "components/sync/service/sync_user_settings.h"
#include "components/user_data_importer/common/importer_data_types.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/base_window.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/shell_dialogs/selected_file_info.h"
#include "url/gurl.h"

namespace cloud_chrome::onboarding {

namespace mojom = cloud_chrome_onboarding::mojom;

namespace {

// The sources imported since the browser started, so going back or reloading
// does not import twice.
std::set<std::string>& ImportedSources() {
  static base::NoDestructor<std::set<std::string>> sources;
  return *sources;
}

std::string SourceKey(const Profile* profile,
                      const user_data_importer::SourceProfile& source) {
  return base::StrCat({profile->GetPath().AsUTF8Unsafe(), "|",
                       base::NumberToString(source.importer_type), "|",
                       source.source_path.AsUTF8Unsafe()});
}

default_browser::DefaultBrowserManager* DefaultBrowsers() {
  return default_browser::DefaultBrowserManager::From(g_browser_process);
}

bool DefaultBrowserIsDisabledByPolicy() {
  const PrefService::Preference* pref =
      g_browser_process->local_state()->FindPreference(
          ::prefs::kDefaultBrowserSettingEnabled);
  return pref && pref->IsManaged() && !pref->GetValue()->GetBool();
}

mojom::DefaultBrowserState ToState(
    shell_integration::DefaultWebClientState state) {
  if (state == shell_integration::IS_DEFAULT) {
    return mojom::DefaultBrowserState::kDefault;
  }
  if (state == shell_integration::UNKNOWN_DEFAULT ||
      DefaultBrowserIsDisabledByPolicy() ||
      !shell_integration::CanSetAsDefaultBrowser()) {
    return mojom::DefaultBrowserState::kUnavailable;
  }
  return mojom::DefaultBrowserState::kNotDefault;
}

mojom::AnalyticsState Analytics() {
  analytics::AnalyticsService* service = analytics::GetAnalyticsService();
  if (!service || !service->started() || !service->eligible()) {
    return mojom::AnalyticsState::kUnavailable;
  }
  if (!service->answered()) {
    return mojom::AnalyticsState::kUnanswered;
  }
  return service->enabled() ? mojom::AnalyticsState::kSharing
                            : mojom::AnalyticsState::kNotSharing;
}

}  // namespace

OnboardingActionsImpl::OnboardingActionsImpl(content::WebContents* web_contents)
    : web_contents_(web_contents) {
  if (account::CloudAccountService* account =
          account::CloudAccountService::Get()) {
    account_observation_.Observe(account);
  }
  ObserveTargets();
}

OnboardingActionsImpl::~OnboardingActionsImpl() {
  // The import itself carries on.
  if (importer_host_) {
    importer_host_->set_observer(nullptr);
  }
  if (select_file_dialog_) {
    select_file_dialog_->ListenerDestroyed();
  }
}

Profile* OnboardingActionsImpl::profile() const {
  return Profile::FromBrowserContext(web_contents_->GetBrowserContext());
}

std::vector<Profile*> OnboardingActionsImpl::TargetProfiles() const {
  std::vector<Profile*> targets{profile()};
  for (Profile* created : SpaceSetup::Get()->GetCreatedProfiles()) {
    if (created != profile()) {
      targets.push_back(created);
    }
  }
  return targets;
}

void OnboardingActionsImpl::GetState(GetStateCallback callback) {
  auto list = std::make_unique<ImporterList>();
  ImporterList* detector = list.get();
  detector->DetectSourceProfiles(
      g_browser_process->GetApplicationLocale(),
      /*include_interactive_profiles=*/true,
      base::BindOnce(&OnboardingActionsImpl::OnSources,
                     weak_factory_.GetWeakPtr(), std::move(callback),
                     std::move(list)));
}

void OnboardingActionsImpl::OnSources(GetStateCallback callback,
                                      std::unique_ptr<ImporterList> list) {
  importer_list_ = std::move(list);
  std::vector<mojom::ImportSourcePtr> sources;
  for (size_t i = 0; i < importer_list_->count(); ++i) {
    const user_data_importer::SourceProfile& source =
        importer_list_->GetSourceProfileAt(i);
    auto entry = mojom::ImportSource::New();
    entry->id = static_cast<int32_t>(i);
    entry->name = base::UTF16ToUTF8(source.importer_name);
    if (!source.profile.empty()) {
      base::StrAppend(&entry->name,
                      {" (", base::UTF16ToUTF8(source.profile), ")"});
    }
    entry->is_bookmarks_file =
        source.importer_type == user_data_importer::TYPE_BOOKMARKS_FILE;
    entry->bookmarks =
        source.services_supported & user_data_importer::FAVORITES;
    entry->history = source.services_supported & user_data_importer::HISTORY;
    entry->passwords =
        source.services_supported & user_data_importer::PASSWORDS;
    entry->form_data =
        source.services_supported & user_data_importer::AUTOFILL_FORM_DATA;
    entry->imported = ImportedSources().contains(SourceKey(profile(), source));
    sources.push_back(std::move(entry));
  }
  if (!DefaultBrowsers()) {
    ReplyState(std::move(callback), std::move(sources),
               mojom::DefaultBrowserState::kUnavailable);
    return;
  }
  DefaultBrowsers()->GetDefaultBrowserState(base::BindOnce(
      &OnboardingActionsImpl::OnDefaultBrowserForState,
      weak_factory_.GetWeakPtr(), std::move(callback), std::move(sources)));
}

void OnboardingActionsImpl::OnDefaultBrowserForState(
    GetStateCallback callback,
    std::vector<mojom::ImportSourcePtr> sources,
    shell_integration::DefaultWebClientState state) {
  ReplyState(std::move(callback), std::move(sources), ToState(state));
}

void OnboardingActionsImpl::ReplyState(
    GetStateCallback callback,
    std::vector<mojom::ImportSourcePtr> sources,
    mojom::DefaultBrowserState default_browser) {
  ObserveTargets();
  auto state = mojom::OnboardingState::New();
#if BUILDFLAG(IS_MAC)
  state->platform = mojom::Platform::kMac;
#else
  state->platform = mojom::Platform::kLinux;
#endif
  state->sources = std::move(sources);
  state->default_browser = default_browser;
  state->spaces_available = IsSpaceLayoutEnabled(profile());
  state->created_spaces = SpaceSetup::Get()->GetCreatedSpaces();
  state->cloud_browsing_enabled = IsCloudBrowsingEnabled(profile());
  state->account = Account();
  last_account_ = state->account.Clone();
  state->analytics = Analytics();
  std::move(callback).Run(std::move(state));
}

void OnboardingActionsImpl::StartImport(int32_t source_id) {
  if (importing_ || !importer_list_ || source_id < 0 ||
      source_id >= static_cast<int32_t>(importer_list_->count())) {
    observers_.Notify(&OnboardingActions::Observer::OnImportFinished, source_id,
                      mojom::ImportResult::kFailed);
    return;
  }
  const user_data_importer::SourceProfile& source =
      importer_list_->GetSourceProfileAt(source_id);
  import_source_id_ = source_id;
  import_key_ = SourceKey(profile(), source);
  importing_ = true;
  if (ImportedSources().contains(import_key_)) {
    FinishImport(mojom::ImportResult::kSucceeded);
    return;
  }

  if (source.importer_type == user_data_importer::TYPE_BOOKMARKS_FILE) {
    select_file_dialog_ = ui::SelectFileDialog::Create(
        this, std::make_unique<ChromeSelectFilePolicy>(web_contents_));
    ui::SelectFileDialog::FileTypeInfo types;
    types.extensions.resize(1);
    types.extensions[0].push_back(FILE_PATH_LITERAL("html"));
    select_file_dialog_->SelectFile(
        ui::SelectFileDialog::SELECT_OPEN_FILE, std::u16string(),
        base::FilePath(), &types, 0, base::FilePath::StringType(),
        web_contents_->GetTopLevelNativeWindow(), nullptr);
    return;
  }
  // Search engines and the home page are settings, and are never imported.
  Import(source, source.services_supported &
                     (user_data_importer::FAVORITES |
                      user_data_importer::HISTORY |
                      user_data_importer::PASSWORDS |
                      user_data_importer::AUTOFILL_FORM_DATA));
}

void OnboardingActionsImpl::Import(
    const user_data_importer::SourceProfile& source,
    uint16_t items) {
  if (!items) {
    FinishImport(mojom::ImportResult::kFailed);
    return;
  }
  import_did_succeed_ = false;
  // From here on the import carries on even if the page goes away, so a reload
  // must not offer it again. Taken back if it fails.
  ImportedSources().insert(import_key_);
  importer_host_ = new ExternalProcessImporterHost();
  importer_host_->set_observer(this);
  importer_host_->set_parent_window(web_contents_->GetTopLevelNativeWindow());
  importer_host_->StartImportSettings(source, profile(), items,
                                      new ProfileWriter(profile()));
}

void OnboardingActionsImpl::ImportItemEnded(
    user_data_importer::ImportItem item) {
  import_did_succeed_ = true;
}

void OnboardingActionsImpl::ImportEnded() {
  importer_host_->set_observer(nullptr);
  importer_host_ = nullptr;
  FinishImport(import_did_succeed_ ? mojom::ImportResult::kSucceeded
                                   : mojom::ImportResult::kFailed);
}

void OnboardingActionsImpl::FileSelected(const ui::SelectedFileInfo& file,
                                         int index) {
  select_file_dialog_ = nullptr;
  user_data_importer::SourceProfile source;
  source.importer_type = user_data_importer::TYPE_BOOKMARKS_FILE;
  source.source_path = file.path();
  Import(source, user_data_importer::FAVORITES);
}

void OnboardingActionsImpl::FileSelectionCanceled() {
  select_file_dialog_ = nullptr;
  FinishImport(mojom::ImportResult::kCancelled);
}

void OnboardingActionsImpl::FinishImport(mojom::ImportResult result) {
  importing_ = false;
  if (result != mojom::ImportResult::kSucceeded) {
    ImportedSources().erase(import_key_);
  }
  observers_.Notify(&OnboardingActions::Observer::OnImportFinished,
                    import_source_id_, result);
}

void OnboardingActionsImpl::SetDefaultBrowser(DefaultBrowserCallback callback) {
  if (!DefaultBrowsers() || DefaultBrowserIsDisabledByPolicy() ||
      !shell_integration::CanSetAsDefaultBrowser()) {
    std::move(callback).Run(mojom::DefaultBrowserState::kUnavailable);
    return;
  }
  default_browser_controller_ = DefaultBrowsers()->CreateControllerFor(
      default_browser::DefaultBrowserEntrypointType::kSettingsPage);
  default_browser_controller_->OnAccepted(
      base::BindOnce(&OnboardingActionsImpl::ReadDefaultBrowser,
                     weak_factory_.GetWeakPtr(), std::move(callback)));
  chrome::startup::default_prompt::UpdatePrefsForDismissedPrompt(profile());
  DefaultBrowserPromptManager::GetInstance()->CloseAllPrompts(
      DefaultBrowserPromptManager::CloseReason::kAccept);
}

void OnboardingActionsImpl::ReadDefaultBrowser(
    DefaultBrowserCallback callback,
    shell_integration::DefaultWebClientState ignored) {
  // Read back: the person can refuse the system's own dialog.
  DefaultBrowsers()->GetDefaultBrowserState(base::BindOnce(
      [](DefaultBrowserCallback callback,
         shell_integration::DefaultWebClientState state) {
        std::move(callback).Run(ToState(state));
      },
      std::move(callback)));
}

void OnboardingActionsImpl::CreateSpaces(
    std::vector<mojom::SpaceRequestPtr> requests,
    CreateSpacesCallback callback) {
  if (!IsSpaceLayoutEnabled(profile())) {
    std::vector<mojom::SpaceResultPtr> results;
    for (const mojom::SpaceRequestPtr& request : requests) {
      results.push_back(mojom::SpaceResult::New(
          request->template_id, mojom::SpaceResultCode::kFailed));
    }
    std::move(callback).Run(std::move(results));
    return;
  }
  OnboardingHost* host = OnboardingHost::Get();
  BrowserWindowInterface* window =
      host && host->contents() == web_contents_
          ? host->opener_window()
          : GlobalBrowserCollection::GetInstance()->FindBrowserWithTab(
                web_contents_);
  SpaceSetup::Get()->CreateSpaces(
      window,
      profile(), std::move(requests),
      base::BindOnce(
          [](base::WeakPtr<OnboardingActionsImpl> self,
             CreateSpacesCallback callback,
             std::vector<mojom::SpaceResultPtr> results) {
            if (self) {
              self->OnSpacesCreated(std::move(callback), std::move(results));
            } else {
              std::move(callback).Run(std::move(results));
            }
          },
          weak_factory_.GetWeakPtr(), std::move(callback)));
}

void OnboardingActionsImpl::OnSpacesCreated(
    CreateSpacesCallback callback,
    std::vector<mojom::SpaceResultPtr> results) {
  ObserveTargets();
  NotifyAccount();
  std::move(callback).Run(std::move(results));
}

void OnboardingActionsImpl::SetCloudBrowsingEnabled(bool enabled,
                                                    BoolCallback callback) {
  for (Profile* target : TargetProfiles()) {
    target->GetPrefs()->SetBoolean(::prefs::kCloudChromeBrowsingEnabled,
                                   enabled);
  }
  std::move(callback).Run(IsCloudBrowsingEnabled(profile()));
}

mojom::AccountStatePtr OnboardingActionsImpl::Account() const {
  auto state = mojom::AccountState::New();
  account::CloudAccountService* account = account::CloudAccountService::Get();
  // The saved account is read through the system's keyring, which can be waiting
  // for a password. The page shows meanwhile, and hears when it is read.
  if (!account || !account->loaded()) {
    return state;
  }
  state->available = true;
  state->signed_in = account->signed_in();
  state->in_progress = account->sign_in_in_progress();
  state->email = account->email();
  state->error =
      sign_in_error_.empty() ? account->link_error() : sign_in_error_;
  if (!state->signed_in) {
    return state;
  }
  state->sync_ready = true;
  for (Profile* target : TargetProfiles()) {
    state->sync_ready &= ProfileChoices::IsSyncReady(target) &&
                         !ProfileChoices::Get()->HasPending(target);
  }
  state->open_tabs = profile()->GetPrefs()->GetBoolean(
      ::prefs::kCloudChromeTabSyncEnabled);
  if (!ProfileChoices::IsSyncReady(profile())) {
    return state;
  }
  const syncer::UserSelectableTypeSet selected =
      SyncServiceFactory::GetForProfile(profile())
          ->GetUserSettings()
          ->GetSelectedTypes();
  state->open_tabs &= selected.Has(syncer::UserSelectableType::kTabs);
  state->bookmarks_and_history =
      selected.Has(syncer::UserSelectableType::kBookmarks) &&
      selected.Has(syncer::UserSelectableType::kHistory);
  state->passwords = selected.Has(syncer::UserSelectableType::kPasswords);
  return state;
}

void OnboardingActionsImpl::ObserveTargets() {
  for (Profile* target : TargetProfiles()) {
    syncer::SyncService* sync = SyncServiceFactory::GetForProfile(target);
    if (sync && !sync_observations_.IsObservingSource(sync)) {
      sync_observations_.AddObservation(sync);
    }
  }
}

void OnboardingActionsImpl::NotifyAccount() {
  mojom::AccountStatePtr account = Account();
  if (last_account_ && account.Equals(last_account_)) {
    return;
  }
  last_account_ = account.Clone();
  observers_.Notify(&OnboardingActions::Observer::OnAccountChanged, *account);
}

void OnboardingActionsImpl::OnCloudAccountChanged() {
  NotifyAccount();
}

void OnboardingActionsImpl::OnStateChanged(syncer::SyncService* sync) {
  NotifyAccount();
}

void OnboardingActionsImpl::OnSyncShutdown(syncer::SyncService* sync) {
  sync_observations_.RemoveObservation(sync);
}

void OnboardingActionsImpl::SignIn() {
  account::CloudAccountService* account = account::CloudAccountService::Get();
  if (!account || account->sign_in_in_progress()) {
    return;
  }
  sign_in_error_.clear();
  sign_in_cancelled_ = false;
  account->SignIn(
      base::BindOnce(
          [](base::WeakPtr<content::WebContents> web_contents,
             const GURL& authorization) {
            if (web_contents) {
              web_contents->OpenURL(
                  content::OpenURLParams(
                      authorization, content::Referrer(),
                      WindowOpenDisposition::kNewForegroundTab,
                      ui::PAGE_TRANSITION_LINK, false),
                  /*navigation_handle_callback=*/{});
            }
          },
          web_contents_->GetWeakPtr()),
      base::BindOnce(&OnboardingActionsImpl::OnSignInFinished,
                     weak_factory_.GetWeakPtr()));
  NotifyAccount();
}

void OnboardingActionsImpl::CancelSignIn() {
  if (account::CloudAccountService* account =
          account::CloudAccountService::Get()) {
    sign_in_cancelled_ = true;
    account->CancelSignIn();
    NotifyAccount();
  }
}

void OnboardingActionsImpl::OnSignInFinished(bool success,
                                             const std::string& message) {
  if (!success && !sign_in_cancelled_) {
    sign_in_error_ = message;
  }
  NotifyAccount();
  if (success) {
    ShowPage();
  }
}

void OnboardingActionsImpl::ShowPage() {
  if (OnboardingHost* host = OnboardingHost::Get();
      host && host->contents() == web_contents_) {
    host->Activate();
    return;
  }
  BrowserWindowInterface* window =
      GlobalBrowserCollection::GetInstance()->FindBrowserWithTab(web_contents_);
  if (!window) {
    return;
  }
  TabStripModel* tabs = window->GetTabStripModel();
  const int index = tabs->GetIndexOfWebContents(web_contents_);
  if (index != TabStripModel::kNoTab) {
    tabs->ActivateTabAt(index);
  }
  spaces::SpaceWindowSwitcher* switcher =
      g_browser_process->GetFeatures()->space_browser_service()
          ->window_switcher();
  if (switcher->IsSpace(window)) {
    switcher->SwitchTo(window);
  } else {
    window->GetWindow()->Activate();
  }
}

void OnboardingActionsImpl::SetSyncChoice(mojom::SyncChoice choice,
                                          bool enabled,
                                          AccountCallback callback) {
  account::CloudAccountService* account = account::CloudAccountService::Get();
  // Refused while signed out: there is no account to keep the choice for.
  if (account && account->signed_in()) {
    ObserveTargets();
    for (Profile* target : TargetProfiles()) {
      ProfileChoices::Get()->ApplySyncChoice(target, choice, enabled);
    }
  }
  mojom::AccountStatePtr state = Account();
  last_account_ = state.Clone();
  std::move(callback).Run(std::move(state));
}

void OnboardingActionsImpl::SetAnalyticsEnabled(bool enabled,
                                                AnalyticsCallback callback) {
  if (Analytics() != mojom::AnalyticsState::kUnavailable) {
    analytics::GetAnalyticsService()->SetEnabled(enabled);
  }
  std::move(callback).Run(Analytics());
}

void OnboardingActionsImpl::Finish() {
  if (OnboardingHost* host = OnboardingHost::Get();
      host && host->contents() == web_contents_) {
    host->Finish();
    return;
  }
  web_contents_->GetController().LoadURL(GURL("chrome://newtab/"), {},
                                         ui::PAGE_TRANSITION_AUTO_TOPLEVEL,
                                         std::string());
}

}  // namespace cloud_chrome::onboarding
