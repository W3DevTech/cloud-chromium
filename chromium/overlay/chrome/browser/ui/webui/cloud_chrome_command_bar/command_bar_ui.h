// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_UI_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_UI_H_

#include <memory>
#include <optional>
#include <string_view>

#include "chrome/browser/ui/webui/cloud_chrome_command_bar/cloud_chrome_command_bar.mojom.h"
#include "chrome/browser/ui/webui/top_chrome/top_chrome_web_ui_controller.h"
#include "chrome/browser/ui/webui/top_chrome/top_chrome_webui_config.h"
#include "content/public/browser/webui_config.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"

namespace cloud_chrome::command_bar {
class CommandBarPageHandler;
}  // namespace cloud_chrome::command_bar

// Host and URL of the Space-aware command bar. A top-chrome WebUI: it is
// hosted in a browser-owned bubble (CommandBarHost), never in a tab, and is
// created fresh for every show.
inline constexpr char kCloudChromeCommandBarHost[] =
    "cloud-chrome-command-bar.top-chrome";
inline constexpr char kCloudChromeCommandBarURL[] =
    "chrome://cloud-chrome-command-bar.top-chrome/";

class CloudChromeCommandBarUI;

class CloudChromeCommandBarUIConfig
    : public DefaultTopChromeWebUIConfig<CloudChromeCommandBarUI> {
 public:
  CloudChromeCommandBarUIConfig();

  // DefaultTopChromeWebUIConfig:
  // Enabled only for non-off-the-record profiles and only behind the
  // kCloudChromeCommandBar feature. Incognito keeps the stock new tab.
  bool IsWebUIEnabled(content::BrowserContext* browser_context) override;
  bool ShouldAutoResizeHost() override;
  // A cached or preloaded page would survive a close; every show gets a fresh
  // page and handler.
  bool IsPreloadable() override;
  std::optional<int> GetCommandIdForTesting() override;
};

class CloudChromeCommandBarUI
    : public TopChromeWebUIController,
      public cloud_chrome::command_bar::mojom::PageHandlerFactory {
 public:
  explicit CloudChromeCommandBarUI(content::WebUI* web_ui);
  CloudChromeCommandBarUI(const CloudChromeCommandBarUI&) = delete;
  CloudChromeCommandBarUI& operator=(const CloudChromeCommandBarUI&) = delete;
  ~CloudChromeCommandBarUI() override;

  void BindInterface(
      mojo::PendingReceiver<
          cloud_chrome::command_bar::mojom::PageHandlerFactory> receiver);

  static constexpr std::string_view GetWebUIName() {
    return "CloudChromeCommandBar";
  }

 private:
  // cloud_chrome::command_bar::mojom::PageHandlerFactory:
  void CreatePageHandler(
      mojo::PendingRemote<cloud_chrome::command_bar::mojom::Page> page,
      mojo::PendingReceiver<cloud_chrome::command_bar::mojom::PageHandler>
          handler) override;

  // Asks the hosting bubble to show itself (TopChromeWebUIController::
  // Embedder::ShowUI). Called through the page handler, which this owns.
  void ShowUI();

  std::unique_ptr<cloud_chrome::command_bar::CommandBarPageHandler>
      page_handler_;
  mojo::Receiver<cloud_chrome::command_bar::mojom::PageHandlerFactory>
      factory_receiver_{this};

  WEB_UI_CONTROLLER_TYPE_DECL();
};

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_UI_H_
