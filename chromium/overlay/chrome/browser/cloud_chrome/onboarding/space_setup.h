// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_SPACE_SETUP_H_
#define CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_SPACE_SETUP_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "chrome/browser/ui/webui/cloud_chrome_onboarding/cloud_chrome_onboarding.mojom.h"

class BrowserWindowInterface;
class PrefRegistrySimple;
class Profile;

namespace cloud_chrome::onboarding {

// Creates the Spaces chosen on the onboarding page and remembers, in Local
// State, which Space and profile each template became. One per browser, so a
// run finishes and is recorded even when its page is closed midway.
class SpaceSetup {
 public:
  using ResultsCallback = base::OnceCallback<void(
      std::vector<cloud_chrome_onboarding::mojom::SpaceResultPtr>)>;
  // Opens a new Space window of `profile`; runs the callback with null on
  // failure.
  using WindowCreator = base::RepeatingCallback<void(
      Profile*,
      base::OnceCallback<void(BrowserWindowInterface*)>)>;

  static SpaceSetup* Get();
  static void RegisterLocalStatePrefs(PrefRegistrySimple* registry);

  SpaceSetup(const SpaceSetup&) = delete;
  SpaceSetup& operator=(const SpaceSetup&) = delete;

  // `window` holds the onboarding page and belongs to `page_profile`.
  // `requests` holds each template at most once, in template order.
  void CreateSpaces(
      BrowserWindowInterface* window,
      Profile* page_profile,
      std::vector<cloud_chrome_onboarding::mojom::SpaceRequestPtr> requests,
      ResultsCallback callback);

  // The templates whose Space still exists.
  std::vector<cloud_chrome_onboarding::mojom::CreatedSpacePtr>
  GetCreatedSpaces() const;

  // The loaded profiles made here for Spaces with their own sign-ins.
  std::vector<Profile*> GetCreatedProfiles() const;

  // Pass a null callback to restore the default.
  void SetWindowCreatorForTesting(WindowCreator creator);

 private:
  friend class base::NoDestructor<SpaceSetup>;
  struct Run;
  struct Record {
    std::string space_id;
    base::FilePath profile_path;
    bool own_sign_ins = false;
  };

  SpaceSetup();
  ~SpaceSetup();

  std::optional<Record> Load(
      cloud_chrome_onboarding::mojom::SpaceTemplate id) const;
  void Save(cloud_chrome_onboarding::mojom::SpaceTemplate id,
            const Record& record);
  static bool IsLive(const Record& record);

  void Next();
  void CreateOwnProfileSpace();
  void OnProfileCreated(Profile* profile);
  void CreateWindowIn(Profile* profile);
  void OnWindowCreated(BrowserWindowInterface* window);
  void Report(cloud_chrome_onboarding::mojom::SpaceResultCode code);
  void Finish();

  std::unique_ptr<Run> run_;
  WindowCreator window_creator_;
  base::WeakPtrFactory<SpaceSetup> weak_factory_{this};
};

}  // namespace cloud_chrome::onboarding

#endif  // CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_SPACE_SETUP_H_
