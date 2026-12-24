// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_ONBOARDING_CLOUD_CHROME_ONBOARDING_UI_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_ONBOARDING_CLOUD_CHROME_ONBOARDING_UI_H_

#include <memory>
#include <string_view>

#include "chrome/browser/ui/webui/cloud_chrome_onboarding/cloud_chrome_onboarding.mojom.h"
#include "content/public/browser/web_ui_controller.h"
#include "content/public/browser/webui_config.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "ui/webui/mojo_web_ui_controller.h"

class CloudChromeOnboardingUI;

namespace cloud_chrome::onboarding {
class CloudChromeOnboardingPageHandler;
}  // namespace cloud_chrome::onboarding

inline constexpr char kCloudChromeOnboardingHost[] = "cloud-chrome-onboarding";
inline constexpr char kCloudChromeOnboardingURL[] =
    "chrome://cloud-chrome-onboarding/";

class CloudChromeOnboardingUIConfig
    : public content::DefaultWebUIConfig<CloudChromeOnboardingUI> {
 public:
  CloudChromeOnboardingUIConfig();

  // Regular profiles only (no Incognito, no Guest). Does not depend on the
  // Cloud browsing setting.
  bool IsWebUIEnabled(content::BrowserContext* browser_context) override;
};

class CloudChromeOnboardingUI
    : public ui::MojoWebUIController,
      public cloud_chrome_onboarding::mojom::PageHandlerFactory {
 public:
  explicit CloudChromeOnboardingUI(content::WebUI* web_ui);
  CloudChromeOnboardingUI(const CloudChromeOnboardingUI&) = delete;
  CloudChromeOnboardingUI& operator=(const CloudChromeOnboardingUI&) = delete;
  ~CloudChromeOnboardingUI() override;

  void BindInterface(
      mojo::PendingReceiver<cloud_chrome_onboarding::mojom::PageHandlerFactory>
          receiver);

  static constexpr std::string_view GetWebUIName() {
    return "CloudChromeOnboarding";
  }

 private:
  // cloud_chrome_onboarding::mojom::PageHandlerFactory:
  void CreatePageHandler(
      mojo::PendingRemote<cloud_chrome_onboarding::mojom::Page> page,
      mojo::PendingReceiver<cloud_chrome_onboarding::mojom::PageHandler>
          handler) override;

  mojo::Receiver<cloud_chrome_onboarding::mojom::PageHandlerFactory>
      factory_receiver_{this};
  std::unique_ptr<cloud_chrome::onboarding::CloudChromeOnboardingPageHandler>
      page_handler_;

  WEB_UI_CONTROLLER_TYPE_DECL();
};

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_ONBOARDING_CLOUD_CHROME_ONBOARDING_UI_H_
