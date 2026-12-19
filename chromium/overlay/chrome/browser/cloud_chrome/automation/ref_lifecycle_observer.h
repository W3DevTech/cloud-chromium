// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_REF_LIFECYCLE_OBSERVER_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_REF_LIFECYCLE_OBSERVER_H_

#include <cstdint>
#include <optional>
#include <string>

#include "base/containers/flat_map.h"
#include "base/memory/raw_ptr.h"
#include "chrome/browser/cloud_chrome/automation/ref_registry.h"
#include "content/public/browser/web_contents_observer.h"

namespace content {
class NavigationHandle;
class RenderFrameHost;
}  // namespace content

namespace cloud_chrome::automation {

// Converts browser-owned lifecycle callbacks into explicit RefRegistry
// invalidations. The observer does not retain Page, RenderFrameHost, or
// NavigationHandle pointers; callers ask it for a value-owned scope while
// constructing a ref and the observer invalidates that scope on lifecycle
// events.
class RefLifecycleObserver final : public content::WebContentsObserver {
 public:
  RefLifecycleObserver(content::WebContents* web_contents,
                       RefRegistry* registry,
                       std::string space_id,
                       uint64_t runtime_generation);
  RefLifecycleObserver(const RefLifecycleObserver&) = delete;
  RefLifecycleObserver& operator=(const RefLifecycleObserver&) = delete;
  ~RefLifecycleObserver() override;

  const std::optional<std::string>& current_page_id() const {
    return current_page_id_;
  }

  // Returns a value-owned scope for a live frame. The returned scope can be
  // paired with a SnapshotBuilder::NodeRef without retaining the frame host.
  std::optional<RefRegistry::Scope> ScopeForFrame(
      const content::RenderFrameHost* render_frame_host) const;

  // content::WebContentsObserver:
  void RenderFrameCreated(content::RenderFrameHost* render_frame_host) override;
  void RenderFrameDeleted(content::RenderFrameHost* render_frame_host) override;
  void PrimaryPageChanged(content::Page& page) override;
  void PrimaryPageWillBeDeactivated(content::Page& page) override;
  void FrameDeleted(content::FrameTreeNodeId frame_tree_node_id) override;
  void RenderFrameHostChanged(content::RenderFrameHost* old_host,
                              content::RenderFrameHost* new_host) override;
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;
  void WebContentsDestroyed() override;

 private:
  static std::string FrameId(content::FrameTreeNodeId frame_tree_node_id);

  std::string AllocatePageId();
  uint64_t DocumentGeneration(
      content::FrameTreeNodeId frame_tree_node_id) const;
  void EnsureDocumentGeneration(
      content::FrameTreeNodeId frame_tree_node_id);
  void InvalidateFrame(content::FrameTreeNodeId frame_tree_node_id);

  raw_ptr<RefRegistry> registry_ = nullptr;
  std::string space_id_;
  uint64_t runtime_generation_ = 0;
  uint64_t next_page_generation_ = 1;
  std::optional<std::string> current_page_id_;
  base::flat_map<content::FrameTreeNodeId, uint64_t> document_generations_;
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_REF_LIFECYCLE_OBSERVER_H_
