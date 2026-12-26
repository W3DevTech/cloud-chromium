// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_tab/cloud_tab_ui.h"

#include <string>
#include <utility>

#include "base/command_line.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_targets.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/grit/cloud_tab_resources.h"
#include "chrome/grit/cloud_tab_resources_map.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/common/url_constants.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "ui/webui/webui_util.h"

CloudTabUIConfig::CloudTabUIConfig()
    : DefaultWebUIConfig(content::kChromeUIUntrustedScheme,
                         cloud_chrome::cloud_tabs::kCloudTabHost) {}

bool CloudTabUIConfig::IsWebUIEnabled(
    content::BrowserContext* browser_context) {
  // Also the page of a tab on an own computer. What a tab may still do there,
  // or in the cloud, its helper decides.
  return !browser_context->IsOffTheRecord() &&
         cloud_chrome::cloud_tabs::MayShowCloudTabPage(
             Profile::FromBrowserContext(browser_context));
}

WEB_UI_CONTROLLER_TYPE_IMPL(CloudTabUI)

CloudTabUI::CloudTabUI(content::WebUI* web_ui)
    : ui::UntrustedWebUIController(web_ui) {
  content::WebUIDataSource* source = content::WebUIDataSource::CreateAndAdd(
      web_ui->GetWebContents()->GetBrowserContext(),
      cloud_chrome::cloud_tabs::kCloudTabUrl);
  // Unknown paths, such as the tab's ID, get the page itself.
  webui::SetupWebUIDataSource(source, kCloudTabResources,
                              IDR_CLOUD_TAB_CLOUD_TAB_HTML);

  using network::mojom::CSPDirectiveName;
  source->OverrideContentSecurityPolicy(
      CSPDirectiveName::ScriptSrc,
      "script-src 'self' chrome-untrusted://resources;");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::StyleSrc,
                                        "style-src 'self';");
  std::string connect_src = "connect-src wss://*.on.boat.dev";
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          "cloudchromium-launcher-origin-for-testing")) {
    connect_src += " ws://127.0.0.1:*";
  }
  source->OverrideContentSecurityPolicy(CSPDirectiveName::ConnectSrc,
                                        connect_src + ";");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::FrameSrc,
                                        "frame-src 'none';");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::FormAction,
                                        "form-action 'none';");
}

CloudTabUI::~CloudTabUI() = default;

void CloudTabUI::BindInterface(
    mojo::PendingReceiver<cloud_tab::mojom::PageHandlerFactory> receiver) {
  factory_receiver_.reset();
  factory_receiver_.Bind(std::move(receiver));
}

void CloudTabUI::CreatePageHandler(
    mojo::PendingRemote<cloud_tab::mojom::Page> page,
    mojo::PendingReceiver<cloud_tab::mojom::PageHandler> handler) {
  // Only the tab that was moved has a helper that knows this address. A typed,
  // duplicated or restored address gets no connection and says so itself.
  // Neither does a document the tab is leaving.
  auto* helper = cloud_chrome::cloud_tabs::CloudTabHelper::FromWebContents(
      web_ui()->GetWebContents());
  content::RenderFrameHost* frame = web_ui()->GetRenderFrameHost();
  if (helper && frame && frame->IsInPrimaryMainFrame()) {
    helper->BindPage(std::move(page), std::move(handler));
  }
}
