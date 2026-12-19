// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_STATUS_CLOUD_CHROME_STATUS_PAGE_HANDLER_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_STATUS_CLOUD_CHROME_STATUS_PAGE_HANDLER_H_

#include "base/memory/raw_ptr.h"
#include "chrome/browser/ui/webui/cloud_chrome_status/cloud_chrome_status.mojom.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/receiver.h"

class BrowserWindowInterface;

namespace cloud_chrome::status {

// Answers chrome://cloud-chrome-status. Every request recomputes the checklist
// from existing native state for the window the page is open in; nothing is
// cached and the page can never supply or alter status.
class CloudChromeStatusPageHandler
    : public cloud_chrome::status::mojom::PageHandler {
 public:
  CloudChromeStatusPageHandler(
      mojo::PendingReceiver<cloud_chrome::status::mojom::PageHandler> receiver,
      BrowserWindowInterface* window);
  CloudChromeStatusPageHandler(const CloudChromeStatusPageHandler&) = delete;
  CloudChromeStatusPageHandler& operator=(
      const CloudChromeStatusPageHandler&) = delete;
  ~CloudChromeStatusPageHandler() override;

  // cloud_chrome::status::mojom::PageHandler:
  void GetStatus(GetStatusCallback callback) override;

 private:
  raw_ptr<BrowserWindowInterface> window_;
  mojo::Receiver<cloud_chrome::status::mojom::PageHandler> receiver_;
};

}  // namespace cloud_chrome::status

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_STATUS_CLOUD_CHROME_STATUS_PAGE_HANDLER_H_
