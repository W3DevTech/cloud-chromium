// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_ONBOARDING_ACTIONS_IMPL_H_
#define CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_ONBOARDING_ACTIONS_IMPL_H_

#include <memory>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_actions.h"
#include "chrome/browser/importer/importer_progress_observer.h"
#include "chrome/browser/shell_integration.h"
#include "components/sync/service/sync_service.h"
#include "components/sync/service/sync_service_observer.h"
#include "ui/shell_dialogs/select_file_dialog.h"

class ExternalProcessImporterHost;
class ImporterList;
class Profile;

namespace default_browser {
class DefaultBrowserController;
}  // namespace default_browser

namespace user_data_importer {
struct SourceProfile;
}  // namespace user_data_importer

namespace cloud_chrome::onboarding {

// The browser side of chrome://cloud-chrome-onboarding.
class OnboardingActionsImpl : public OnboardingActions,
                              public importer::ImporterProgressObserver,
                              public ui::SelectFileDialog::Listener,
                              public account::CloudAccountService::Observer,
                              public syncer::SyncServiceObserver {
 public:
  explicit OnboardingActionsImpl(content::WebContents* web_contents);
  ~OnboardingActionsImpl() override;

  // OnboardingActions:
  void GetState(GetStateCallback callback) override;
  void StartImport(int32_t source_id) override;
  void SetDefaultBrowser(DefaultBrowserCallback callback) override;
  void CreateSpaces(
      std::vector<cloud_chrome_onboarding::mojom::SpaceRequestPtr> requests,
      CreateSpacesCallback callback) override;
  void SetCloudBrowsingEnabled(bool enabled, BoolCallback callback) override;
  void SignIn() override;
  void CancelSignIn() override;
  void SetSyncChoice(cloud_chrome_onboarding::mojom::SyncChoice choice,
                     bool enabled,
                     AccountCallback callback) override;
  void SetAnalyticsEnabled(bool enabled, AnalyticsCallback callback) override;
  void Finish() override;

  // importer::ImporterProgressObserver:
  void ImportStarted() override {}
  void ImportItemStarted(user_data_importer::ImportItem item) override {}
  void ImportItemEnded(user_data_importer::ImportItem item) override;
  void ImportEnded() override;

  // ui::SelectFileDialog::Listener:
  void FileSelected(const ui::SelectedFileInfo& file, int index) override;
  void FileSelectionCanceled() override;

  // account::CloudAccountService::Observer:
  void OnCloudAccountChanged() override;

  // syncer::SyncServiceObserver:
  void OnStateChanged(syncer::SyncService* sync) override;
  void OnSyncShutdown(syncer::SyncService* sync) override;

 private:
  Profile* profile() const;
  // The page's profile and the profiles the page created.
  std::vector<Profile*> TargetProfiles() const;
  cloud_chrome_onboarding::mojom::AccountStatePtr Account() const;
  void ObserveTargets();
  void NotifyAccount();

  void OnSources(GetStateCallback callback, std::unique_ptr<ImporterList> list);
  void OnDefaultBrowserForState(
      GetStateCallback callback,
      std::vector<cloud_chrome_onboarding::mojom::ImportSourcePtr> sources,
      shell_integration::DefaultWebClientState state);
  void ReplyState(
      GetStateCallback callback,
      std::vector<cloud_chrome_onboarding::mojom::ImportSourcePtr> sources,
      cloud_chrome_onboarding::mojom::DefaultBrowserState default_browser);
  void ReadDefaultBrowser(DefaultBrowserCallback callback,
                          shell_integration::DefaultWebClientState ignored);

  void Import(const user_data_importer::SourceProfile& source, uint16_t items);
  void FinishImport(cloud_chrome_onboarding::mojom::ImportResult result);

  void OnSpacesCreated(
      CreateSpacesCallback callback,
      std::vector<cloud_chrome_onboarding::mojom::SpaceResultPtr> results);
  void OnSignInFinished(bool success, const std::string& message);
  void ShowPage();

  // Outlives the page's handler, which owns this.
  const raw_ptr<content::WebContents> web_contents_;

  std::unique_ptr<ImporterList> importer_list_;
  // Deletes itself when the import ends.
  raw_ptr<ExternalProcessImporterHost> importer_host_ = nullptr;
  scoped_refptr<ui::SelectFileDialog> select_file_dialog_;
  int32_t import_source_id_ = -1;
  std::string import_key_;
  bool importing_ = false;
  bool import_did_succeed_ = false;

  std::unique_ptr<default_browser::DefaultBrowserController>
      default_browser_controller_;

  std::string sign_in_error_;
  bool sign_in_cancelled_ = false;
  cloud_chrome_onboarding::mojom::AccountStatePtr last_account_;

  base::ScopedObservation<account::CloudAccountService,
                          account::CloudAccountService::Observer>
      account_observation_{this};
  base::ScopedMultiSourceObservation<syncer::SyncService,
                                     syncer::SyncServiceObserver>
      sync_observations_{this};
  base::WeakPtrFactory<OnboardingActionsImpl> weak_factory_{this};
};

}  // namespace cloud_chrome::onboarding

#endif  // CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_ONBOARDING_ACTIONS_IMPL_H_
