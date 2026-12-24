// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_chrome_onboarding/cloud_chrome_onboarding_ui.h"

#include <utility>

#include "chrome/browser/cloud_chrome/onboarding/onboarding_actions.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/webui/cloud_chrome_onboarding/cloud_chrome_onboarding_page_handler.h"
#include "chrome/grit/cloud_chrome_onboarding_resources.h"
#include "chrome/grit/cloud_chrome_onboarding_resources_map.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/common/url_constants.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "ui/webui/webui_util.h"

CloudChromeOnboardingUIConfig::CloudChromeOnboardingUIConfig()
    : content::DefaultWebUIConfig<CloudChromeOnboardingUI>(
          content::kChromeUIScheme,
          kCloudChromeOnboardingHost) {}

bool CloudChromeOnboardingUIConfig::IsWebUIEnabled(
    content::BrowserContext* browser_context) {
  return Profile::FromBrowserContext(browser_context)->IsRegularProfile();
}

CloudChromeOnboardingUI::CloudChromeOnboardingUI(content::WebUI* web_ui)
    : ui::MojoWebUIController(web_ui) {
  content::WebUIDataSource* source = content::WebUIDataSource::CreateAndAdd(
      Profile::FromWebUI(web_ui), kCloudChromeOnboardingHost);
  webui::SetupWebUIDataSource(source, kCloudChromeOnboardingResources,
                              IDR_CLOUD_CHROME_ONBOARDING_INDEX_HTML);

  // The page talks over Mojo only and needs nothing from the network.
  using network::mojom::CSPDirectiveName;
  source->OverrideContentSecurityPolicy(CSPDirectiveName::ConnectSrc,
                                        "connect-src 'none';");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::FrameSrc,
                                        "frame-src 'none';");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::FormAction,
                                        "form-action 'none';");
}

CloudChromeOnboardingUI::~CloudChromeOnboardingUI() = default;

WEB_UI_CONTROLLER_TYPE_IMPL(CloudChromeOnboardingUI)

void CloudChromeOnboardingUI::BindInterface(
    mojo::PendingReceiver<cloud_chrome_onboarding::mojom::PageHandlerFactory>
        receiver) {
  factory_receiver_.reset();
  factory_receiver_.Bind(std::move(receiver));
}

void CloudChromeOnboardingUI::CreatePageHandler(
    mojo::PendingRemote<cloud_chrome_onboarding::mojom::Page> page,
    mojo::PendingReceiver<cloud_chrome_onboarding::mojom::PageHandler>
        handler) {
  page_handler_ = std::make_unique<
      cloud_chrome::onboarding::CloudChromeOnboardingPageHandler>(
      std::move(handler), std::move(page),
      cloud_chrome::onboarding::CreateOnboardingActions(
          web_ui()->GetWebContents()));
}
