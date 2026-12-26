// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_STATUS_CLOUD_CHROME_STATUS_UI_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_STATUS_CLOUD_CHROME_STATUS_UI_H_

#include <memory>
#include <string_view>

#include "chrome/browser/ui/webui/cloud_chrome_status/cloud_chrome_status.mojom.h"
#include "content/public/browser/webui_config.h"
#include "content/public/browser/web_ui_controller.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "ui/webui/mojo_web_ui_controller.h"

class CloudChromeStatusUI;

namespace cloud_chrome::status {
class CloudChromeStatusPageHandler;
}  // namespace cloud_chrome::status

// Host and URL of the cloud browsing status page. Registered only when the
// Labs Cloud browsing preference (or the --enable-cloud-browsing switch) is
// on for the profile or a computer is paired; otherwise it does not exist.
inline constexpr char kCloudChromeStatusHost[] = "cloud-chrome-status";
inline constexpr char kCloudChromeStatusURL[] = "chrome://cloud-chrome-status/";

class CloudChromeStatusUIConfig
    : public content::DefaultWebUIConfig<CloudChromeStatusUI> {
 public:
  CloudChromeStatusUIConfig();

  // Only non-off-the-record profiles with cloud tabs available.
  bool IsWebUIEnabled(content::BrowserContext* browser_context) override;
};

class CloudChromeStatusUI : public ui::MojoWebUIController,
                            public cloud_chrome::status::mojom::PageHandlerFactory {
 public:
  explicit CloudChromeStatusUI(content::WebUI* web_ui);
  CloudChromeStatusUI(const CloudChromeStatusUI&) = delete;
  CloudChromeStatusUI& operator=(const CloudChromeStatusUI&) = delete;
  ~CloudChromeStatusUI() override;

  void BindInterface(
      mojo::PendingReceiver<cloud_chrome::status::mojom::PageHandlerFactory>
          receiver);

  static constexpr std::string_view GetWebUIName() {
    return "CloudChromeStatus";
  }

 private:
  // cloud_chrome::status::mojom::PageHandlerFactory:
  void CreatePageHandler(
      mojo::PendingReceiver<cloud_chrome::status::mojom::PageHandler> handler)
      override;

  mojo::Receiver<cloud_chrome::status::mojom::PageHandlerFactory>
      factory_receiver_{this};
  std::unique_ptr<cloud_chrome::status::CloudChromeStatusPageHandler>
      page_handler_;

  WEB_UI_CONTROLLER_TYPE_DECL();
};

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_STATUS_CLOUD_CHROME_STATUS_UI_H_
