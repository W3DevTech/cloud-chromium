// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SPACE_WATCHER_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SPACE_WATCHER_H_

#include <map>
#include <memory>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"

class BrowserWindowInterface;

namespace content {
class WebContents;
}

namespace cloud_chrome::local_agent {

// Watches an agent Space that no agent holds for the person using it: a press,
// a key or a touch in a page, a navigation the browser itself started (address
// bar, reload, back), or a tab added to or moved into it. Looking, scrolling,
// switching to it and closing a tab are not use.
class AgentSpaceWatcher final : public TabStripModelObserver {
 public:
  // `on_used` runs once, at the first use.
  AgentSpaceWatcher(BrowserWindowInterface* window, base::OnceClosure on_used);
  AgentSpaceWatcher(const AgentSpaceWatcher&) = delete;
  AgentSpaceWatcher& operator=(const AgentSpaceWatcher&) = delete;
  ~AgentSpaceWatcher() override;

  // TabStripModelObserver:
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;

 private:
  class Tab;

  void Watch(content::WebContents* contents);
  void Used();

  base::OnceClosure on_used_;
  std::map<content::WebContents*, std::unique_ptr<Tab>> tabs_;
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SPACE_WATCHER_H_
