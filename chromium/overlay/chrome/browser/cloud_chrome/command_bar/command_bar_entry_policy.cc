// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_entry_policy.h"

namespace cloud_chrome::command_bar {

bool ShouldOfferCommandBar(const CommandBarEntryFacts& facts) {
  return facts.feature_enabled && facts.normal_window &&
         !facts.off_the_record && facts.supports_tab_strip &&
         facts.has_service;
}

}  // namespace cloud_chrome::command_bar
