// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_space_watcher.h"

#include <utility>

#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "third_party/blink/public/common/input/web_input_event.h"

namespace cloud_chrome::local_agent {

class AgentSpaceWatcher::Tab final : public content::WebContentsObserver {
 public:
  Tab(AgentSpaceWatcher* watcher, content::WebContents* contents)
      : content::WebContentsObserver(contents), watcher_(watcher) {}

  // content::WebContentsObserver:
  void DidGetUserInteraction(const blink::WebInputEvent& event) override {
    if (event.GetType() != blink::WebInputEvent::Type::kGestureScrollBegin) {
      watcher_->Used();
    }
  }
  void DidStartNavigation(content::NavigationHandle* handle) override {
    if (handle->IsInPrimaryMainFrame() && !handle->IsRendererInitiated()) {
      watcher_->Used();
    }
  }

 private:
  const raw_ptr<AgentSpaceWatcher> watcher_;
};

AgentSpaceWatcher::AgentSpaceWatcher(BrowserWindowInterface* window,
                                     base::OnceClosure on_used)
    : on_used_(std::move(on_used)) {
  TabStripModel* model = window->GetTabStripModel();
  model->AddObserver(this);
  for (int i = 0; i < model->count(); ++i) {
    Watch(model->GetWebContentsAt(i));
  }
}

AgentSpaceWatcher::~AgentSpaceWatcher() = default;

void AgentSpaceWatcher::OnTabStripModelChanged(
    TabStripModel* tab_strip_model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  switch (change.type()) {
    case TabStripModelChange::kInserted:
      for (const auto& inserted : change.GetInsert()->contents) {
        Watch(inserted.contents);
      }
      Used();
      break;
    case TabStripModelChange::kReplaced:
      tabs_.erase(change.GetReplace()->old_contents);
      Watch(change.GetReplace()->new_contents);
      Used();
      break;
    case TabStripModelChange::kRemoved:
      for (const auto& removed : change.GetRemove()->contents) {
        tabs_.erase(removed.contents);
      }
      break;
    case TabStripModelChange::kMoved:
    case TabStripModelChange::kSelectionOnly:
      break;
  }
}

void AgentSpaceWatcher::Watch(content::WebContents* contents) {
  if (contents) {
    tabs_[contents] = std::make_unique<Tab>(this, contents);
  }
}

void AgentSpaceWatcher::Used() {
  if (on_used_) {
    std::move(on_used_).Run();
  }
}

}  // namespace cloud_chrome::local_agent
