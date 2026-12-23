// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service_factory.h"

#include <memory>

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service.h"
#include "chrome/browser/profiles/profile.h"

namespace cloud_chrome::cloud_tabs {

// static
CloudTabService* CloudTabServiceFactory::GetForProfile(Profile* profile) {
  return static_cast<CloudTabService*>(
      GetInstance()->GetServiceForBrowserContext(profile, /*create=*/true));
}

// static
CloudTabService* CloudTabServiceFactory::GetForProfileIfExists(
    Profile* profile) {
  return static_cast<CloudTabService*>(
      GetInstance()->GetServiceForBrowserContext(profile, /*create=*/false));
}

// static
CloudTabServiceFactory* CloudTabServiceFactory::GetInstance() {
  static base::NoDestructor<CloudTabServiceFactory> instance;
  return instance.get();
}

CloudTabServiceFactory::CloudTabServiceFactory()
    : ProfileKeyedServiceFactory("CloudTabService",
                                 ProfileSelections::BuildForRegularProfile()) {}

CloudTabServiceFactory::~CloudTabServiceFactory() = default;

std::unique_ptr<KeyedService>
CloudTabServiceFactory::BuildServiceInstanceForBrowserContext(
    content::BrowserContext* context) const {
  return std::make_unique<CloudTabService>(
      Profile::FromBrowserContext(context));
}

}  // namespace cloud_chrome::cloud_tabs
