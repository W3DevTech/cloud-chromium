// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/ref_lifecycle_observer.h"

#include <limits>
#include <utility>

#include "base/strings/string_number_conversions.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"

namespace cloud_chrome::automation {

RefLifecycleObserver::RefLifecycleObserver(content::WebContents* web_contents,
                                           RefRegistry* registry,
                                           std::string space_id,
                                           uint64_t runtime_generation)
    : content::WebContentsObserver(web_contents),
      registry_(registry),
      space_id_(std::move(space_id)),
      runtime_generation_(runtime_generation),
      current_page_id_(AllocatePageId()) {}

RefLifecycleObserver::~RefLifecycleObserver() = default;

std::optional<RefRegistry::Scope> RefLifecycleObserver::ScopeForFrame(
    const content::RenderFrameHost* render_frame_host) const {
  if (!render_frame_host || !current_page_id_) {
    return std::nullopt;
  }

  const content::FrameTreeNodeId frame_tree_node_id =
      render_frame_host->GetFrameTreeNodeId();
  if (!frame_tree_node_id) {
    return std::nullopt;
  }

  return RefRegistry::Scope{
      .space_id = space_id_,
      .page_id = *current_page_id_,
      .frame_id = FrameId(frame_tree_node_id),
      .document_generation = DocumentGeneration(frame_tree_node_id),
      .runtime_generation = runtime_generation_,
  };
}

void RefLifecycleObserver::RenderFrameCreated(
    content::RenderFrameHost* render_frame_host) {
  if (!render_frame_host) {
    return;
  }
  EnsureDocumentGeneration(render_frame_host->GetFrameTreeNodeId());
}

void RefLifecycleObserver::RenderFrameDeleted(
    content::RenderFrameHost* render_frame_host) {
  if (!render_frame_host) {
    return;
  }
  const content::FrameTreeNodeId frame_tree_node_id =
      render_frame_host->GetFrameTreeNodeId();
  InvalidateFrame(frame_tree_node_id);
  document_generations_.erase(frame_tree_node_id);
}

void RefLifecycleObserver::PrimaryPageChanged(content::Page&) {
  if (registry_ && current_page_id_) {
    registry_->InvalidateNavigation(space_id_, *current_page_id_);
  }
  current_page_id_ = AllocatePageId();
  document_generations_.clear();
}

void RefLifecycleObserver::PrimaryPageWillBeDeactivated(content::Page&) {
  if (registry_ && current_page_id_) {
    registry_->InvalidateNavigation(space_id_, *current_page_id_);
  }
}

void RefLifecycleObserver::FrameDeleted(
    content::FrameTreeNodeId frame_tree_node_id) {
  InvalidateFrame(frame_tree_node_id);
  document_generations_.erase(frame_tree_node_id);
}

void RefLifecycleObserver::RenderFrameHostChanged(
    content::RenderFrameHost*,
    content::RenderFrameHost* new_host) {
  if (!new_host) {
    return;
  }
  EnsureDocumentGeneration(new_host->GetFrameTreeNodeId());
}

void RefLifecycleObserver::DidFinishNavigation(
    content::NavigationHandle* navigation_handle) {
  if (!navigation_handle || !navigation_handle->HasCommitted() || !registry_ ||
      !current_page_id_) {
    return;
  }

  content::RenderFrameHost* render_frame_host =
      navigation_handle->GetRenderFrameHost();
  if (!render_frame_host) {
    return;
  }

  const content::FrameTreeNodeId frame_tree_node_id =
      render_frame_host->GetFrameTreeNodeId();
  if (!frame_tree_node_id) {
    return;
  }
  EnsureDocumentGeneration(frame_tree_node_id);
  const uint64_t document_generation =
      DocumentGeneration(frame_tree_node_id);
  const std::optional<RefRegistry::Scope> scope =
      ScopeForFrame(render_frame_host);
  if (!scope) {
    return;
  }

  RefRegistry::Scope document_scope = *scope;
  document_scope.document_generation = document_generation;
  if (navigation_handle->IsSameDocument()) {
    registry_->InvalidateDocumentSnapshots(document_scope);
    return;
  }

  registry_->InvalidateDocumentNavigation(document_scope);
  document_generations_[frame_tree_node_id] =
      document_generation == std::numeric_limits<uint64_t>::max()
          ? 1
          : document_generation + 1;
}

void RefLifecycleObserver::WebContentsDestroyed() {
  if (!registry_) {
    return;
  }
  const uint64_t replacement_generation =
      runtime_generation_ == std::numeric_limits<uint64_t>::max()
          ? 0
          : runtime_generation_ + 1;
  registry_->InvalidateRuntimeReplacement(space_id_, replacement_generation);
}

// static
std::string RefLifecycleObserver::FrameId(
    content::FrameTreeNodeId frame_tree_node_id) {
  return "frame-" + base::NumberToString(frame_tree_node_id.value());
}

std::string RefLifecycleObserver::AllocatePageId() {
  return "page-" + base::NumberToString(next_page_generation_++);
}

uint64_t RefLifecycleObserver::DocumentGeneration(
    content::FrameTreeNodeId frame_tree_node_id) const {
  auto generation = document_generations_.find(frame_tree_node_id);
  return generation == document_generations_.end() ? 1 : generation->second;
}

void RefLifecycleObserver::EnsureDocumentGeneration(
    content::FrameTreeNodeId frame_tree_node_id) {
  if (frame_tree_node_id &&
      !document_generations_.contains(frame_tree_node_id)) {
    document_generations_.emplace(frame_tree_node_id, 1);
  }
}

void RefLifecycleObserver::InvalidateFrame(
    content::FrameTreeNodeId frame_tree_node_id) {
  if (!registry_ || !current_page_id_ || !frame_tree_node_id) {
    return;
  }
  registry_->InvalidateFrameDetach(space_id_, *current_page_id_,
                                   FrameId(frame_tree_node_id));
}

}  // namespace cloud_chrome::automation
