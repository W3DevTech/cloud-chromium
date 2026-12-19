// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "base/functional/bind.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/time/time.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/automation/native_page_runtime.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/javascript_dialogs/app_modal_dialog_controller.h"
#include "components/javascript_dialogs/app_modal_dialog_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/test/embedded_test_server/embedded_test_server.h"

namespace cloud_chrome::automation {
namespace {

using SourceCloseResult = NativePageRuntime::Result;

bool IsConfirmedClosed(const SourceCloseResult& result) {
  if (!result.has_value()) {
    return false;
  }
  const base::DictValue* payload = result->FindDict("result");
  return payload && payload->FindBool("closed").value_or(false);
}

class NativePageRuntimeBrowserTest : public InProcessBrowserTest {
 protected:
  std::string CreateLocalSpace() {
    auto* service = g_browser_process->GetFeatures()->space_browser_service();
    const std::vector<std::string> before = service->registry()->GetSpaceIds();
    service->CreateLocalSpace();
    std::string created_id;
    const bool ready = base::test::RunUntil([&] {
      for (const std::string& id : service->registry()->GetSpaceIds()) {
        if (id.starts_with("local-") &&
            std::find(before.begin(), before.end(), id) == before.end() &&
            service->registry()->GetBrowserWindow(id) &&
            service->registry()->GetProfile(id)) {
          created_id = id;
          return true;
        }
      }
      return false;
    });
    return ready ? created_id : std::string();
  }
};

IN_PROC_BROWSER_TEST_F(NativePageRuntimeBrowserTest,
                       SourceCloseWaitsForWebContentsDestroyed) {
  auto* service = g_browser_process->GetFeatures()->space_browser_service();
  ASSERT_NE(service, nullptr);
  embedded_test_server()->AddDefaultHandlers(GetChromeTestDataDir());
  ASSERT_TRUE(embedded_test_server()->Start());

  const std::string local_space_id = CreateLocalSpace();
  ASSERT_FALSE(local_space_id.empty());
  Profile* profile = service->registry()->GetProfile(local_space_id);
  ASSERT_NE(profile, nullptr);
  BrowserWindowInterface* window =
      service->registry()->GetBrowserWindow(local_space_id);
  ASSERT_NE(window, nullptr);
  ASSERT_NE(window->GetTabStripModel(), nullptr);
  auto* tabs = window->GetTabStripModel();
  content::WebContents* ordinary = tabs->GetActiveWebContents();
  ASSERT_NE(ordinary, nullptr);
  const GURL ordinary_url = embedded_test_server()->GetURL("/title1.html");
  ASSERT_TRUE(content::NavigateToURL(ordinary, ordinary_url));

  auto extra = content::WebContents::Create(
      content::WebContents::CreateParams(profile));
  ASSERT_NE(extra, nullptr);
  tabs->AppendWebContents(std::move(extra), false);
  content::WebContents* beforeunload = tabs->GetWebContentsAt(tabs->count() - 1);
  ASSERT_NE(beforeunload, nullptr);
  const GURL beforeunload_url =
      embedded_test_server()->GetURL("/beforeunload.html");
  ASSERT_TRUE(content::NavigateToURL(beforeunload, beforeunload_url));
  content::PrepContentsForBeforeUnloadTest(beforeunload);

  auto canceled_contents = content::WebContents::Create(
      content::WebContents::CreateParams(profile));
  ASSERT_NE(canceled_contents, nullptr);
  tabs->AppendWebContents(std::move(canceled_contents), false);
  content::WebContents* canceled_beforeunload =
      tabs->GetWebContentsAt(tabs->count() - 1);
  ASSERT_NE(canceled_beforeunload, nullptr);
  const GURL canceled_beforeunload_url =
      embedded_test_server()->GetURL("/beforeunload.html?cancel=1");
  ASSERT_TRUE(content::NavigateToURL(canceled_beforeunload,
                                     canceled_beforeunload_url));
  content::PrepContentsForBeforeUnloadTest(canceled_beforeunload);

  auto revoked_contents = content::WebContents::Create(
      content::WebContents::CreateParams(profile));
  ASSERT_NE(revoked_contents, nullptr);
  tabs->AppendWebContents(std::move(revoked_contents), false);
  content::WebContents* revoked_beforeunload =
      tabs->GetWebContentsAt(tabs->count() - 1);
  ASSERT_NE(revoked_beforeunload, nullptr);
  const GURL revoked_url =
      embedded_test_server()->GetURL("/beforeunload.html?revoke=1");
  ASSERT_TRUE(content::NavigateToURL(revoked_beforeunload, revoked_url));
  content::PrepContentsForBeforeUnloadTest(revoked_beforeunload);

  // Model the production arrangement: the source remains in a background
  // tab while the user is looking at the foreground transfer panel.
  auto transfer_panel_contents = content::WebContents::Create(
      content::WebContents::CreateParams(profile));
  ASSERT_NE(transfer_panel_contents, nullptr);
  tabs->AppendWebContents(std::move(transfer_panel_contents), true);
  content::WebContents* transfer_panel = tabs->GetActiveWebContents();
  ASSERT_NE(transfer_panel, nullptr);
  const int initial_tab_count = tabs->count();
  ASSERT_EQ(initial_tab_count, 5);
  const auto activate_transfer_panel = [&]() {
    const int panel_index = tabs->GetIndexOfWebContents(transfer_panel);
    if (panel_index == TabStripModel::kNoTab) {
      return false;
    }
    tabs->ActivateTabAt(panel_index);
    return tabs->GetActiveWebContents() == transfer_panel;
  };

  constexpr std::string_view kProductSpaceId = "product-native-close-test";
  constexpr std::string_view kChannelToken = "test-channel";
  constexpr std::string_view kPrincipalId = "test-owner";
  ASSERT_TRUE(service->BindProductSpaceForProfile(
      profile, std::string(kProductSpaceId), std::string(kChannelToken), 1));
  ASSERT_EQ(service->ApplyProductControlLease(
                profile, kProductSpaceId, "human", std::string(kPrincipalId),
                1, base::Time::Now() + base::Minutes(2), 1),
            cloud_chrome::spaces::SpaceControlLeaseRegistry::ApplyResult::
                kApplied);
  NativePageRuntime runtime(service->GetWeakPtr(), local_space_id,
                            std::string(kProductSpaceId),
                            std::string(kChannelToken),
                            profile->GetPath().AsUTF8Unsafe(), 1);
  auto listed = runtime.ListTransferSources(profile, kPrincipalId, 1);
  ASSERT_TRUE(listed.has_value());
  ASSERT_EQ(listed->size(), 4u);
  const auto ordinary_source =
      std::find_if(listed->begin(), listed->end(), [&](const auto& source) {
        return source.url == ordinary_url.spec();
      });
  const auto beforeunload_source =
      std::find_if(listed->begin(), listed->end(), [&](const auto& source) {
        return source.url == beforeunload_url.spec();
      });
  ASSERT_NE(ordinary_source, listed->end());
  ASSERT_NE(beforeunload_source, listed->end());
  const auto canceled_source =
      std::find_if(listed->begin(), listed->end(), [&](const auto& source) {
        return source.url == canceled_beforeunload_url.spec();
      });
  ASSERT_NE(canceled_source, listed->end());
  const auto revoked_source =
      std::find_if(listed->begin(), listed->end(), [&](const auto& source) {
        return source.url == revoked_url.spec();
      });
  ASSERT_NE(revoked_source, listed->end());

  base::test::TestFuture<SourceCloseResult> ordinary_closed;
  runtime.CloseTransferSourceIfUnchanged(
      profile, kPrincipalId, 1, ordinary_source->page_id,
      ordinary_source->tab_generation, ordinary_source->document_identity,
      ordinary_source->url, base::Time::Now() + base::Seconds(30),
      ordinary_closed.GetCallback(), base::DoNothing());
  ASSERT_TRUE(ordinary_closed.Wait());
  EXPECT_TRUE(IsConfirmedClosed(ordinary_closed.Get()));
  EXPECT_EQ(tabs->count(), initial_tab_count - 1);

  ASSERT_EQ(tabs->GetActiveWebContents(), transfer_panel);
  base::test::TestFuture<SourceCloseResult> confirmed_after_dialog;
  runtime.CloseTransferSourceIfUnchanged(
      profile, kPrincipalId, 1, beforeunload_source->page_id,
      beforeunload_source->tab_generation,
      beforeunload_source->document_identity, beforeunload_source->url,
      base::Time::Now() + base::Seconds(30),
      confirmed_after_dialog.GetCallback(), base::DoNothing());
  auto* dialog = ui_test_utils::WaitForAppModalDialog();
  ASSERT_NE(dialog, nullptr);
  EXPECT_FALSE(confirmed_after_dialog.IsReady());
  EXPECT_EQ(tabs->count(), initial_tab_count - 1);
  dialog->view()->AcceptAppModalDialog();
  ASSERT_TRUE(confirmed_after_dialog.Wait());
  EXPECT_TRUE(IsConfirmedClosed(confirmed_after_dialog.Get()));
  EXPECT_EQ(tabs->count(), initial_tab_count - 2);

  // Chromium may activate the source tab while its native beforeunload
  // prompt is open. The product flow returns to the transfer panel before a
  // separate decision, so restore that foreground precondition here.
  ASSERT_TRUE(activate_transfer_panel());
  int stale_close_confirmations = 0;
  base::test::TestFuture<SourceCloseResult> canceled_close;
  runtime.CloseTransferSourceIfUnchanged(
      profile, kPrincipalId, 1, canceled_source->page_id,
      canceled_source->tab_generation, canceled_source->document_identity,
      canceled_source->url, base::Time::Now() + base::Seconds(30),
      canceled_close.GetCallback(),
      base::BindRepeating(
          [](int* count) { ++*count; }, &stale_close_confirmations));
  auto* canceled_dialog = ui_test_utils::WaitForAppModalDialog();
  ASSERT_NE(canceled_dialog, nullptr);
  canceled_dialog->view()->CancelAppModalDialog();
  ASSERT_TRUE(canceled_close.Wait());
  SourceCloseResult canceled_result = canceled_close.Take();
  ASSERT_FALSE(canceled_result.has_value());
  EXPECT_EQ(canceled_result.error().code, "REF_STALE");
  // Dismissing the native dialog leaves the background source alive and the
  // transfer's close proof unconfirmed.
  EXPECT_NE(tabs->GetIndexOfWebContents(canceled_beforeunload),
            TabStripModel::kNoTab);
  ASSERT_TRUE(content::ExecJs(canceled_beforeunload,
                              "window.onbeforeunload = null"));
  const GURL replacement_url = embedded_test_server()->GetURL("/title2.html");
  ASSERT_TRUE(content::NavigateToURL(canceled_beforeunload, replacement_url));
  EXPECT_EQ(stale_close_confirmations, 0);
  EXPECT_NE(tabs->GetIndexOfWebContents(canceled_beforeunload),
            TabStripModel::kNoTab);
  EXPECT_EQ(tabs->count(), initial_tab_count - 2);

  // The dialog can remain open while the authoritative lease changes. The
  // guard installed for this close must revalidate after acceptance and veto
  // destruction under the replacement lease. Start from the transfer panel
  // again after the prior dialog and source navigation.
  ASSERT_TRUE(activate_transfer_panel());
  base::test::TestFuture<SourceCloseResult> revoked_close;
  runtime.CloseTransferSourceIfUnchanged(
      profile, kPrincipalId, 1, revoked_source->page_id,
      revoked_source->tab_generation, revoked_source->document_identity,
      revoked_source->url, base::Time::Now() + base::Seconds(30),
      revoked_close.GetCallback(), base::DoNothing());
  auto* revoked_dialog = ui_test_utils::WaitForAppModalDialog();
  ASSERT_NE(revoked_dialog, nullptr);
  ASSERT_EQ(service->ApplyProductControlLease(
                profile, kProductSpaceId, "human", "replacement-owner", 2,
                base::Time::Now() + base::Minutes(2), 1),
            cloud_chrome::spaces::SpaceControlLeaseRegistry::ApplyResult::
                kApplied);
  revoked_dialog->view()->AcceptAppModalDialog();
  ASSERT_TRUE(revoked_close.Wait());
  SourceCloseResult revoked_result = revoked_close.Take();
  ASSERT_FALSE(revoked_result.has_value());
  EXPECT_EQ(revoked_result.error().code, "REF_STALE");
  EXPECT_NE(tabs->GetIndexOfWebContents(revoked_beforeunload),
            TabStripModel::kNoTab);
  EXPECT_EQ(revoked_beforeunload->GetLastCommittedURL(), revoked_url);
  EXPECT_EQ(tabs->count(), initial_tab_count - 2);

  // The rejected transfer deliberately leaves this fixture's handler alive.
  // Disarm it after verifying retention so browser shutdown can close the tab.
  ASSERT_TRUE(content::ExecJs(revoked_beforeunload,
                              "window.onbeforeunload = null"));
  service->RemoveLocalSpace(local_space_id);
}

}  // namespace
}  // namespace cloud_chrome::automation
