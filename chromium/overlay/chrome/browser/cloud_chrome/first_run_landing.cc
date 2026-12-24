// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/first_run_landing.h"

#include <string>

#include "base/command_line.h"
#include "base/strings/strcat.h"
#include "chrome/browser/browser_process.h"
#include "chrome/common/chrome_switches.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"

namespace cloud_chrome {

namespace {

constexpr char kPendingPref[] = "cloud_chrome.onboarding.pending";
constexpr char kResumeCountPref[] = "cloud_chrome.onboarding.resume_count";
constexpr char kStepPref[] = "cloud_chrome.onboarding.step";
constexpr int kMaxResumes = 3;

PrefService* LocalState() {
  return g_browser_process ? g_browser_process->local_state() : nullptr;
}

bool HasSwitch(const char* name) {
  return base::CommandLine::ForCurrentProcess()->HasSwitch(name);
}

}  // namespace

GURL GetFirstRunLandingUrl() {
  const base::CommandLine* command_line =
      base::CommandLine::ForCurrentProcess();
  if (command_line->HasSwitch(switches::kCloudChromeFirstRunUrl)) {
    GURL url(
        command_line->GetSwitchValueASCII(switches::kCloudChromeFirstRunUrl));
    if (url.is_valid()) {
      return url;
    }
  }
  return GURL(kOnboardingUrl);
}

bool ShouldAddFirstRunLandingTab(bool is_first_run) {
  // An explicit --cloudchromium-first-run-url opts a run (including a forced
  // one) into the landing tab, so tests can exercise it against a local page.
  return is_first_run && HasSwitch(switches::kCloudChromeFirstRunUrl);
}

bool ShouldShowFirstRunWindow(bool is_first_run) {
  if (HasSwitch(switches::kNoFirstRun) || HasSwitch(switches::kForceFirstRun) ||
      HasSwitch(switches::kCloudChromeFirstRunUrl) ||
      HasSwitch(switches::kApp) || HasSwitch(switches::kAppId)) {
    return false;
  }
  return is_first_run || IsOnboardingPending();
}

bool ReplacesChromiumFirstRun() {
  return HasSwitch(switches::kCloudChromeFirstRunUrl) ||
         !HasSwitch(switches::kForceFirstRun);
}

void RegisterOnboardingLocalStatePrefs(PrefRegistrySimple* registry) {
  registry->RegisterBooleanPref(kPendingPref, false);
  registry->RegisterIntegerPref(kResumeCountPref, 0);
  registry->RegisterStringPref(kStepPref, std::string());
}

void MarkOnboardingPending() {
  PrefService* prefs = LocalState();
  prefs->SetInteger(
      kResumeCountPref,
      prefs->GetBoolean(kPendingPref)
          ? prefs->GetInteger(kResumeCountPref) + 1
          : 0);
  prefs->SetBoolean(kPendingPref, true);
  // On disk at once: it must survive a crash.
  prefs->CommitPendingWrite();
}

void ClearOnboardingPending() {
  PrefService* prefs = LocalState();
  prefs->ClearPref(kPendingPref);
  prefs->ClearPref(kResumeCountPref);
  prefs->ClearPref(kStepPref);
  prefs->CommitPendingWrite();
}

bool IsOnboardingPending() {
  PrefService* prefs = LocalState();
  return prefs && prefs->GetBoolean(kPendingPref) &&
         prefs->GetInteger(kResumeCountPref) < kMaxResumes;
}

void SaveOnboardingStep(std::string_view step) {
  PrefService* prefs = LocalState();
  if (prefs->GetString(kStepPref) == step) {
    return;
  }
  prefs->SetString(kStepPref, step);
  prefs->SetInteger(kResumeCountPref, 0);
  prefs->CommitPendingWrite();
}

GURL GetOnboardingResumeUrl() {
  const std::string step = LocalState()->GetString(kStepPref);
  return step.empty() ? GURL(kOnboardingUrl)
                      : GURL(base::StrCat({kOnboardingUrl, "#", step}));
}

}  // namespace cloud_chrome
