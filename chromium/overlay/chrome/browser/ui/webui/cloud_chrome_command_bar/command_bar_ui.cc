// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_chrome_command_bar/command_bar_ui.h"

#include <utility>

#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_features.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/embedder_browser_window_features.h"
#include "chrome/browser/ui/webui/cloud_chrome_command_bar/command_bar_page_handler.h"
#include "chrome/browser/ui/webui/favicon_source.h"
#include "chrome/browser/ui/webui/webui_embedding_context.h"
#include "chrome/grit/cloud_chrome_command_bar_resources.h"
#include "chrome/grit/cloud_chrome_command_bar_resources_map.h"
#include "components/favicon_base/favicon_url_parser.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/common/url_constants.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "ui/webui/webui_util.h"

CloudChromeCommandBarUIConfig::CloudChromeCommandBarUIConfig()
    : DefaultTopChromeWebUIConfig(content::kChromeUIScheme,
                                  kCloudChromeCommandBarHost) {}

bool CloudChromeCommandBarUIConfig::IsWebUIEnabled(
    content::BrowserContext* browser_context) {
  return !browser_context->IsOffTheRecord() &&
         base::FeatureList::IsEnabled(
             cloud_chrome::command_bar::kCloudChromeCommandBar) &&
         cloud_chrome::IsSpacesEnabled(
             Profile::FromBrowserContext(browser_context));
}

bool CloudChromeCommandBarUIConfig::ShouldAutoResizeHost() {
  return true;
}

bool CloudChromeCommandBarUIConfig::IsPreloadable() {
  return false;
}

std::optional<int> CloudChromeCommandBarUIConfig::GetCommandIdForTesting() {
  return std::nullopt;
}

CloudChromeCommandBarUI::CloudChromeCommandBarUI(content::WebUI* web_ui)
    : TopChromeWebUIController(web_ui) {
  Profile* profile = Profile::FromWebUI(web_ui);
  content::WebUIDataSource* source = content::WebUIDataSource::CreateAndAdd(
      profile, kCloudChromeCommandBarHost);
  webui::SetupWebUIDataSource(source, kCloudChromeCommandBarResources,
                              IDR_CLOUD_CHROME_COMMAND_BAR_INDEX_HTML);

  // Favicons for open-tab and URL rows come from the profile's own local
  // favicon cache through chrome://favicon2, which the default WebUI CSP
  // already allows for images.
  content::URLDataSource::Add(
      profile, std::make_unique<FaviconSource>(
                   profile, chrome::FaviconUrlFormat::kFavicon2));

  // The page needs nothing from the network.
  using network::mojom::CSPDirectiveName;
  source->OverrideContentSecurityPolicy(CSPDirectiveName::ConnectSrc,
                                        "connect-src 'none';");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::FrameSrc,
                                        "frame-src 'none';");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::FormAction,
                                        "form-action 'none';");
}

CloudChromeCommandBarUI::~CloudChromeCommandBarUI() = default;

WEB_UI_CONTROLLER_TYPE_IMPL(CloudChromeCommandBarUI)

void CloudChromeCommandBarUI::BindInterface(
    mojo::PendingReceiver<cloud_chrome::command_bar::mojom::PageHandlerFactory>
        receiver) {
  factory_receiver_.reset();
  factory_receiver_.Bind(std::move(receiver));
}

void CloudChromeCommandBarUI::CreatePageHandler(
    mojo::PendingRemote<cloud_chrome::command_bar::mojom::Page> page,
    mojo::PendingReceiver<cloud_chrome::command_bar::mojom::PageHandler>
        handler) {
  // The service is found from the embedding window, never from anything the
  // page says. No window or no service means no handler: the page stays
  // blank and inert.
  BrowserWindowInterface* browser =
      webui::GetBrowserWindowInterface(web_ui()->GetWebContents());
  EmbedderBrowserWindowFeatures* features =
      browser ? EmbedderBrowserWindowFeatures::From(browser) : nullptr;
  cloud_chrome::command_bar::CommandBarService* service =
      features ? features->command_bar_service() : nullptr;
  if (!service) {
    return;
  }
  page_handler_ = std::make_unique<cloud_chrome::command_bar::CommandBarPageHandler>(
      std::move(handler), std::move(page), service->GetWeakPtr(),
      base::BindRepeating(&CloudChromeCommandBarUI::ShowUI,
                          base::Unretained(this)));
}

void CloudChromeCommandBarUI::ShowUI() {
  // The bubble is created hidden (the page is not preloadable, so it is never
  // "ready to show"); it appears only when the page asks, after its first
  // frame. Without this call the widget exists but is never shown.
  if (auto embedder = this->embedder()) {
    embedder->ShowUI();
  }
}
