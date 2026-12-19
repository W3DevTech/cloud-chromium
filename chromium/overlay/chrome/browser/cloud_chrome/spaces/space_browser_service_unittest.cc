// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"

#include <memory>

#include "chrome/browser/cloud_chrome/spaces/space_sidebar_controller.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::spaces {

TEST(SpaceBrowserServiceTest, SharesRuntimeStateButScopesSelectionControllers) {
  SpaceBrowserService service;

  std::unique_ptr<SpaceSidebarController> first =
      service.CreateSidebarController();
  std::unique_ptr<SpaceSidebarController> second =
      service.CreateSidebarController();

  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  EXPECT_NE(first.get(), second.get());
  EXPECT_NE(service.registry(), nullptr);
  EXPECT_NE(service.control_leases(), nullptr);
  EXPECT_NE(service.browser_controller(), nullptr);
}

}  // namespace cloud_chrome::spaces
