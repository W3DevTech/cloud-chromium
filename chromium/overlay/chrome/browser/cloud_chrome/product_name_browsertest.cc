// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Browser tests for the CloudChromium product name. The branded resource
// strings and the title of a normal tabbed window must say CloudChromium, not
// the upstream "Chromium" product name.

#include <string>

#include "base/test/run_until.h"
#include "build/build_config.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/grit/branded_strings.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "content/public/test/browser_test.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/l10n/l10n_util.h"
#include "url/gurl.h"

namespace cloud_chrome {

class CloudChromiumProductNameBrowserTest : public InProcessBrowserTest {};

// The product name resources carry the branded name. The macOS helper and app
// menu names are only compiled into mac builds, so they are guarded.
IN_PROC_BROWSER_TEST_F(CloudChromiumProductNameBrowserTest,
                       ProductNameStrings) {
  EXPECT_EQ(u"CloudChromium", l10n_util::GetStringUTF16(IDS_PRODUCT_NAME));
  EXPECT_EQ(u"CloudChromium",
            l10n_util::GetStringUTF16(IDS_SHORT_PRODUCT_NAME));

#if BUILDFLAG(IS_MAC)
  EXPECT_EQ(u"CloudChromium",
            l10n_util::GetStringUTF16(IDS_APP_MENU_PRODUCT_NAME));
  EXPECT_EQ(u"CloudChromium Helper",
            l10n_util::GetStringUTF16(IDS_HELPER_NAME));
  EXPECT_EQ(u"CloudChromium Helper",
            l10n_util::GetStringUTF16(IDS_SHORT_HELPER_NAME));
#endif
}

// A normal tabbed window title is built from the window title format, so it
// must end with the product name (on macOS the native title is the page title
// alone; the product name is in the accessible title instead).
IN_PROC_BROWSER_TEST_F(CloudChromiumProductNameBrowserTest,
                       TabbedWindowTitleIncludesProductName) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), GURL("data:text/html,<title>Example page</title>")));

  BrowserView* view = BrowserView::GetBrowserViewForBrowser(browser());
  ASSERT_TRUE(view);

  // The title format itself carries the product name and the page title.
  const std::u16string formatted =
      l10n_util::GetStringFUTF16(IDS_BROWSER_WINDOW_TITLE_FORMAT,
                                 u"Example page");
  EXPECT_NE(std::u16string::npos, formatted.find(u"CloudChromium"));

  // The real window title of the tabbed window also carries it. Navigating
  // updates the title asynchronously, so wait for it.
  ASSERT_TRUE(base::test::RunUntil([&] {
#if BUILDFLAG(IS_MAC)
    return view->GetAccessibleWindowTitle().find(u"CloudChromium") !=
           std::u16string::npos;
#else
    return view->GetWindowTitle().find(u"CloudChromium") !=
           std::u16string::npos;
#endif
  })) << "window title never contained CloudChromium";
}

}  // namespace cloud_chrome
