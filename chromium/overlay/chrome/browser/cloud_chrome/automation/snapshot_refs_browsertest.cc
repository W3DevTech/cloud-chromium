// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/ref_lifecycle_observer.h"
#include "chrome/browser/cloud_chrome/automation/ref_registry.h"

#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::automation {

class SnapshotRefsBrowserTest : public InProcessBrowserTest {};

IN_PROC_BROWSER_TEST_F(SnapshotRefsBrowserTest,
                       InvalidatesRefsAcrossDocumentAndSameDocumentNavigation) {
  ASSERT_TRUE(embedded_test_server()->Start());

  content::WebContents* web_contents =
      browser()->GetTabStripModel()->GetActiveWebContents();
  ASSERT_NE(web_contents, nullptr);
  ASSERT_NE(web_contents->GetPrimaryMainFrame(), nullptr);

  RefRegistry registry;
  RefLifecycleObserver observer(web_contents, &registry, "space-a", 7);
  std::optional<RefRegistry::Scope> initial_scope =
      observer.ScopeForFrame(web_contents->GetPrimaryMainFrame());
  ASSERT_TRUE(initial_scope);

  RefRegistry::RegistrationResult initial_ref = registry.Register(
      *initial_scope,
      SnapshotBuilder::NodeRef{.snapshot_generation = 1, .node_id = 1});
  ASSERT_TRUE(initial_ref.has_value());

  ASSERT_TRUE(content::NavigateToURL(
      web_contents, embedded_test_server()->GetURL("/title1.html")));

  RefRegistry::ResolveResult stale_after_navigation =
      registry.Resolve(*initial_ref);
  ASSERT_FALSE(stale_after_navigation.has_value());
  EXPECT_EQ(stale_after_navigation.error().invalidation_reason,
            RefRegistry::InvalidationReason::kNavigation);

  std::optional<RefRegistry::Scope> navigated_scope =
      observer.ScopeForFrame(web_contents->GetPrimaryMainFrame());
  ASSERT_TRUE(navigated_scope);
  RefRegistry::RegistrationResult same_document_ref = registry.Register(
      *navigated_scope,
      SnapshotBuilder::NodeRef{.snapshot_generation = 2, .node_id = 2});
  ASSERT_TRUE(same_document_ref.has_value());

  EXPECT_EQ(1, content::EvalJs(
                   web_contents,
                   "history.pushState({}, '', '#same-document'); 1")
                   .ExtractInt());
  base::RunLoop().RunUntilIdle();

  RefRegistry::ResolveResult stale_after_same_document_navigation =
      registry.Resolve(*same_document_ref);
  ASSERT_FALSE(stale_after_same_document_navigation.has_value());
  EXPECT_EQ(stale_after_same_document_navigation.error().invalidation_reason,
            RefRegistry::InvalidationReason::kSnapshotReplaced);
}

}  // namespace cloud_chrome::automation
