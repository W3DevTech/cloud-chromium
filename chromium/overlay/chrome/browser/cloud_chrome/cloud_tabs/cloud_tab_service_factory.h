// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_SERVICE_FACTORY_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_SERVICE_FACTORY_H_

#include "base/no_destructor.h"
#include "chrome/browser/profiles/profile_keyed_service_factory.h"

class Profile;

namespace cloud_chrome::cloud_tabs {

class CloudTabService;

class CloudTabServiceFactory : public ProfileKeyedServiceFactory {
 public:
  static CloudTabService* GetForProfile(Profile* profile);
  // Does not create one, for a tab that is going away.
  static CloudTabService* GetForProfileIfExists(Profile* profile);
  static CloudTabServiceFactory* GetInstance();

 private:
  friend base::NoDestructor<CloudTabServiceFactory>;

  CloudTabServiceFactory();
  ~CloudTabServiceFactory() override;

  std::unique_ptr<KeyedService> BuildServiceInstanceForBrowserContext(
      content::BrowserContext* context) const override;
};

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_SERVICE_FACTORY_H_
