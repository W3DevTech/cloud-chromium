// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_consent.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/uuid.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_batch.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"

namespace cloud_chrome::analytics {
namespace {

constexpr char kAnsweredPref[] = "cloud_chrome.analytics.answered";
constexpr char kEnabledPref[] = "cloud_chrome.analytics.enabled";
constexpr char kIdPref[] = "cloud_chrome.analytics.id";
constexpr char kLastVersionPref[] = "cloud_chrome.analytics.last_version";

std::string RandomId() {
  return base::Uuid::GenerateRandomV4().AsLowercaseString();
}

}  // namespace

// static
void AnalyticsConsent::RegisterPrefs(PrefRegistrySimple* registry) {
  registry->RegisterBooleanPref(kAnsweredPref, false);
  registry->RegisterBooleanPref(kEnabledPref, false);
  registry->RegisterStringPref(kIdPref, std::string());
  registry->RegisterStringPref(kLastVersionPref, std::string());
}

AnalyticsConsent::AnalyticsConsent(PrefService* local_state,
                                   IdGenerator generator)
    : local_state_(local_state),
      generator_(generator ? std::move(generator)
                           : base::BindRepeating(&RandomId)) {
  Heal();
}

AnalyticsConsent::~AnalyticsConsent() = default;

bool AnalyticsConsent::answered() const {
  return local_state_->GetBoolean(kAnsweredPref);
}

bool AnalyticsConsent::enabled() const {
  return local_state_->GetBoolean(kEnabledPref) &&
         IsValidAnalyticsId(local_state_->GetString(kIdPref));
}

std::string AnalyticsConsent::id() const {
  return enabled() ? local_state_->GetString(kIdPref) : std::string();
}

std::string AnalyticsConsent::last_version() const {
  return enabled() ? local_state_->GetString(kLastVersionPref) : std::string();
}

void AnalyticsConsent::Enable() {
  if (!enabled()) {
    std::string id = generator_.Run();
    if (!IsValidAnalyticsId(id)) {
      // A generator that makes something else is a bug; stay off.
      Disable();
      return;
    }
    local_state_->SetString(kIdPref, id);
    local_state_->SetString(kLastVersionPref, std::string());
  }
  local_state_->SetBoolean(kEnabledPref, true);
  local_state_->SetBoolean(kAnsweredPref, true);
  Commit();
}

void AnalyticsConsent::Disable() {
  local_state_->SetBoolean(kEnabledPref, false);
  local_state_->SetBoolean(kAnsweredPref, true);
  local_state_->ClearPref(kIdPref);
  local_state_->ClearPref(kLastVersionPref);
  Commit();
}

void AnalyticsConsent::SetLastVersion(const std::string& version) {
  if (!enabled() || !IsValidVersion(version)) {
    return;
  }
  local_state_->SetString(kLastVersionPref, version);
}

void AnalyticsConsent::Heal() {
  const bool yes = local_state_->GetBoolean(kEnabledPref);
  const bool has_id = !local_state_->GetString(kIdPref).empty();
  if (yes && !IsValidAnalyticsId(local_state_->GetString(kIdPref))) {
    // A yes whose id is missing or damaged is not trusted: it becomes a no,
    // and the person is asked again only through Settings (answered stays).
    local_state_->SetBoolean(kEnabledPref, false);
    local_state_->ClearPref(kIdPref);
    local_state_->ClearPref(kLastVersionPref);
    Commit();
  } else if (yes && !answered()) {
    local_state_->SetBoolean(kAnsweredPref, true);
    Commit();
  } else if (!yes && (has_id || !local_state_->GetString(kLastVersionPref)
                                      .empty())) {
    local_state_->ClearPref(kIdPref);
    local_state_->ClearPref(kLastVersionPref);
    Commit();
  }
}

void AnalyticsConsent::Commit() {
  local_state_->CommitPendingWrite();
}

}  // namespace cloud_chrome::analytics
