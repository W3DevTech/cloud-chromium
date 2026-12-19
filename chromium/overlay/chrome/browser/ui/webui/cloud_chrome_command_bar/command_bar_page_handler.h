// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_PAGE_HANDLER_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_PAGE_HANDLER_H_

#include <cstdint>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/ui/webui/cloud_chrome_command_bar/cloud_chrome_command_bar.mojom.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"

namespace cloud_chrome::command_bar {

// Forwards the page's calls to the window's CommandBarService and the
// service's snapshots to the page. It holds no state of its own and makes no
// decision: every show id, query id and row token the page sends is validated
// by the service in the browser process, and the page can never name a Space,
// window, tab or URL. Mojo struct conversion is the only logic here.
//
// The service is held weakly: it belongs to the window and may be destroyed
// before the WebUI that talks to it.
class CommandBarPageHandler : public mojom::PageHandler,
                              public CommandBarService::Observer {
 public:
  // `show_ui` presents the hosting bubble; it is run when the page asks to be
  // shown (PageHandler.ShowUI) and holds no authority beyond that.
  CommandBarPageHandler(mojo::PendingReceiver<mojom::PageHandler> receiver,
                        mojo::PendingRemote<mojom::Page> page,
                        base::WeakPtr<CommandBarService> service,
                        base::RepeatingClosure show_ui);
  CommandBarPageHandler(const CommandBarPageHandler&) = delete;
  CommandBarPageHandler& operator=(const CommandBarPageHandler&) = delete;
  ~CommandBarPageHandler() override;

  // mojom::PageHandler:
  void ShowUI() override;
  void Query(uint64_t show_id, uint64_t query_id, const std::string& text) override;
  void SetScope(uint64_t show_id,
                mojom::Scope scope,
                SetScopeCallback callback) override;
  void Execute(uint64_t show_id,
               const std::string& item_id,
               ExecuteCallback callback) override;
  void Close() override;

  // CommandBarService::Observer:
  void OnItemsChanged(const CommandBarSnapshot& snapshot) override;
  void OnReset() override;

 private:
  mojo::Receiver<mojom::PageHandler> receiver_;
  mojo::Remote<mojom::Page> page_;
  base::WeakPtr<CommandBarService> service_;
  base::RepeatingClosure show_ui_;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_PAGE_HANDLER_H_
