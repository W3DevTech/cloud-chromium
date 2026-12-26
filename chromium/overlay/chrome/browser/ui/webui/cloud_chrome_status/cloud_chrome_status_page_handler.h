// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_STATUS_CLOUD_CHROME_STATUS_PAGE_HANDLER_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_STATUS_CLOUD_CHROME_STATUS_PAGE_HANDLER_H_

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "chrome/browser/ui/webui/cloud_chrome_status/cloud_chrome_status.mojom.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/receiver.h"

class BrowserWindowInterface;

namespace content {
class WebContents;
}  // namespace content

namespace cloud_chrome::status {

// Answers chrome://cloud-chrome-status. Every request recomputes the checklist
// from existing native state for the window the page is open in; nothing is
// cached and the page can never supply or alter status. The person's own
// computers are asked how they are before answering; a page an agent has
// control of is not told about them.
class CloudChromeStatusPageHandler
    : public cloud_chrome::status::mojom::PageHandler {
 public:
  CloudChromeStatusPageHandler(
      mojo::PendingReceiver<cloud_chrome::status::mojom::PageHandler> receiver,
      BrowserWindowInterface* window,
      content::WebContents* contents);
  CloudChromeStatusPageHandler(const CloudChromeStatusPageHandler&) = delete;
  CloudChromeStatusPageHandler& operator=(
      const CloudChromeStatusPageHandler&) = delete;
  ~CloudChromeStatusPageHandler() override;

  // cloud_chrome::status::mojom::PageHandler:
  void GetStatus(GetStatusCallback callback) override;

 private:
  void Reply(GetStatusCallback callback);
  bool Held();

  raw_ptr<BrowserWindowInterface> window_;
  // Owns the WebUI that owns this.
  raw_ptr<content::WebContents> contents_;
  mojo::Receiver<cloud_chrome::status::mojom::PageHandler> receiver_;
  base::WeakPtrFactory<CloudChromeStatusPageHandler> weak_factory_{this};
};

}  // namespace cloud_chrome::status

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_STATUS_CLOUD_CHROME_STATUS_PAGE_HANDLER_H_
