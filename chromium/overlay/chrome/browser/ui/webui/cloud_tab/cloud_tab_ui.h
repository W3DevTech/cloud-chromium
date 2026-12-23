// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_TAB_CLOUD_TAB_UI_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_TAB_CLOUD_TAB_UI_H_

#include "chrome/browser/ui/webui/cloud_tab/cloud_tab.mojom.h"
#include "content/public/browser/webui_config.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "ui/webui/untrusted_web_ui_controller.h"

class CloudTabUI;

class CloudTabUIConfig : public content::DefaultWebUIConfig<CloudTabUI> {
 public:
  CloudTabUIConfig();
  bool IsWebUIEnabled(content::BrowserContext* browser_context) override;
};

// chrome-untrusted://cloud-tab/<id>, the page that draws a cloud tab.
class CloudTabUI : public ui::UntrustedWebUIController,
                   public cloud_tab::mojom::PageHandlerFactory {
 public:
  explicit CloudTabUI(content::WebUI* web_ui);
  CloudTabUI(const CloudTabUI&) = delete;
  CloudTabUI& operator=(const CloudTabUI&) = delete;
  ~CloudTabUI() override;

  void BindInterface(
      mojo::PendingReceiver<cloud_tab::mojom::PageHandlerFactory> receiver);

 private:
  // cloud_tab::mojom::PageHandlerFactory:
  void CreatePageHandler(
      mojo::PendingRemote<cloud_tab::mojom::Page> page,
      mojo::PendingReceiver<cloud_tab::mojom::PageHandler> handler) override;

  mojo::Receiver<cloud_tab::mojom::PageHandlerFactory> factory_receiver_{this};

  WEB_UI_CONTROLLER_TYPE_DECL();
};

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_TAB_CLOUD_TAB_UI_H_
