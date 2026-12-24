// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/onboarding/onboarding_host.h"

namespace cloud_chrome::onboarding {

namespace {

OnboardingHost* g_host = nullptr;

}  // namespace

// static
OnboardingHost* OnboardingHost::Get() {
  return g_host;
}

// static
void OnboardingHost::Set(OnboardingHost* host) {
  g_host = host;
}

OnboardingHost::~OnboardingHost() {
  if (g_host == this) {
    g_host = nullptr;
  }
}

}  // namespace cloud_chrome::onboarding
