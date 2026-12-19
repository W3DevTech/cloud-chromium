// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/command_bar/command_bar_entry_policy.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::command_bar {

namespace {

CommandBarEntryFacts Offerable() {
  CommandBarEntryFacts facts;
  facts.feature_enabled = true;
  facts.normal_window = true;
  facts.off_the_record = false;
  facts.supports_tab_strip = true;
  facts.has_service = true;
  return facts;
}

}  // namespace

TEST(CommandBarEntryPolicyTest, NormalSpaceWindowOpensTheBar) {
  EXPECT_TRUE(ShouldOfferCommandBar(Offerable()));
}

TEST(CommandBarEntryPolicyTest, FlagOffKeepsStockNewTab) {
  CommandBarEntryFacts facts = Offerable();
  facts.feature_enabled = false;
  EXPECT_FALSE(ShouldOfferCommandBar(facts));
}

TEST(CommandBarEntryPolicyTest, OffTheRecordKeepsStockNewTab) {
  CommandBarEntryFacts facts = Offerable();
  facts.off_the_record = true;
  EXPECT_FALSE(ShouldOfferCommandBar(facts));
}

TEST(CommandBarEntryPolicyTest, PopupAppAndOtherWindowTypesKeepStockNewTab) {
  CommandBarEntryFacts facts = Offerable();
  facts.normal_window = false;
  EXPECT_FALSE(ShouldOfferCommandBar(facts));
}

TEST(CommandBarEntryPolicyTest, WindowWithoutATabStripKeepsStockNewTab) {
  CommandBarEntryFacts facts = Offerable();
  facts.supports_tab_strip = false;
  EXPECT_FALSE(ShouldOfferCommandBar(facts));
}

TEST(CommandBarEntryPolicyTest, WindowWithoutAServiceKeepsStockNewTab) {
  CommandBarEntryFacts facts = Offerable();
  facts.has_service = false;
  EXPECT_FALSE(ShouldOfferCommandBar(facts));
}

TEST(CommandBarEntryPolicyTest, EveryConditionIsRequired) {
  // Flip each fact alone from the all-good state; none may open the bar.
  bool CommandBarEntryFacts::*const fields[] = {
      &CommandBarEntryFacts::feature_enabled,
      &CommandBarEntryFacts::normal_window,
      &CommandBarEntryFacts::supports_tab_strip,
      &CommandBarEntryFacts::has_service,
  };
  for (auto field : fields) {
    CommandBarEntryFacts facts = Offerable();
    facts.*field = false;
    EXPECT_FALSE(ShouldOfferCommandBar(facts));
  }
  CommandBarEntryFacts facts = Offerable();
  facts.off_the_record = true;
  EXPECT_FALSE(ShouldOfferCommandBar(facts));
}

}  // namespace cloud_chrome::command_bar
