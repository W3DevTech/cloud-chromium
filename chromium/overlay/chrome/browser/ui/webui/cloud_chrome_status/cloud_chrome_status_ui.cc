// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_chrome_status/cloud_chrome_status_ui.h"

#include <utility>

#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_targets.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/webui/cloud_chrome_status/cloud_chrome_status_page_handler.h"
#include "chrome/browser/ui/webui/webui_embedding_context.h"
#include "chrome/grit/cloud_chrome_status_resources.h"
#include "chrome/grit/cloud_chrome_status_resources_map.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/common/url_constants.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "ui/webui/webui_util.h"

CloudChromeStatusUIConfig::CloudChromeStatusUIConfig()
    : content::DefaultWebUIConfig<CloudChromeStatusUI>(
          content::kChromeUIScheme,
          kCloudChromeStatusHost) {}

bool CloudChromeStatusUIConfig::IsWebUIEnabled(
    content::BrowserContext* browser_context) {
  // With Labs off and no computer paired the page is not registered at all:
  // chrome://cloud-chrome-status is not a chrome:// page for that profile.
  return !browser_context->IsOffTheRecord() &&
         cloud_chrome::cloud_tabs::AreCloudTabsAvailable(
             Profile::FromBrowserContext(browser_context));
}

CloudChromeStatusUI::CloudChromeStatusUI(content::WebUI* web_ui)
    : ui::MojoWebUIController(web_ui) {
  content::WebUIDataSource* source = content::WebUIDataSource::CreateAndAdd(
      Profile::FromWebUI(web_ui), kCloudChromeStatusHost);
  webui::SetupWebUIDataSource(source, kCloudChromeStatusResources,
                              IDR_CLOUD_CHROME_STATUS_INDEX_HTML);

  // The page reads status over Mojo and needs nothing from the network.
  using network::mojom::CSPDirectiveName;
  source->OverrideContentSecurityPolicy(CSPDirectiveName::ConnectSrc,
                                        "connect-src 'none';");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::FrameSrc,
                                        "frame-src 'none';");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::FormAction,
                                        "form-action 'none';");
}

CloudChromeStatusUI::~CloudChromeStatusUI() = default;

WEB_UI_CONTROLLER_TYPE_IMPL(CloudChromeStatusUI)

void CloudChromeStatusUI::BindInterface(
    mojo::PendingReceiver<
        cloud_chrome::status::mojom::PageHandlerFactory> receiver) {
  factory_receiver_.reset();
  factory_receiver_.Bind(std::move(receiver));
}

void CloudChromeStatusUI::CreatePageHandler(
    mojo::PendingReceiver<cloud_chrome::status::mojom::PageHandler> handler) {
  // The window the page is open in: the status is always that window's, never
  // a global merged view, and never anything the page supplies.
  BrowserWindowInterface* browser =
      webui::GetBrowserWindowInterface(web_ui()->GetWebContents());
  page_handler_ =
      std::make_unique<cloud_chrome::status::CloudChromeStatusPageHandler>(
          std::move(handler), browser, web_ui()->GetWebContents());
}
