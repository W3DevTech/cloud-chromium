// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_REMOTE_CLOUD_CHROME_REMOTE_UI_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_REMOTE_CLOUD_CHROME_REMOTE_UI_H_

#include "content/public/browser/web_ui_controller.h"
#include "content/public/browser/webui_config.h"
#include "chrome/browser/ui/webui/cloud_chrome_remote/cloud_chrome_remote.mojom.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "ui/webui/mojo_web_ui_controller.h"

namespace cloud_chrome::remote { class CloudChromeLoginHandler; }

class CloudChromeRemoteUI : public ui::MojoWebUIController,
                            public cloud_chrome::remote::mojom::PageHandlerFactory {
 public:
  explicit CloudChromeRemoteUI(content::WebUI* web_ui);
  ~CloudChromeRemoteUI() override;

  bool IsJavascriptErrorReportingEnabled() override;
  void BindInterface(mojo::PendingReceiver<cloud_chrome::remote::mojom::PageHandlerFactory> receiver);
  void CreatePageHandler(mojo::PendingReceiver<cloud_chrome::remote::mojom::PageHandler> receiver) override;
 private:
  std::unique_ptr<cloud_chrome::remote::CloudChromeLoginHandler> login_handler_;
  mojo::Receiver<cloud_chrome::remote::mojom::PageHandlerFactory> factory_receiver_{this};
  WEB_UI_CONTROLLER_TYPE_DECL();
};

class CloudChromeRemoteUIConfig
    : public content::DefaultWebUIConfig<CloudChromeRemoteUI> {
 public:
  CloudChromeRemoteUIConfig();

  bool IsWebUIEnabled(content::BrowserContext* browser_context) override;
};

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_REMOTE_CLOUD_CHROME_REMOTE_UI_H_
