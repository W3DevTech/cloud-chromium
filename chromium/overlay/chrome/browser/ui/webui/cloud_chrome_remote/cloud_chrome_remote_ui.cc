// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/cloud_chrome_remote/cloud_chrome_remote_ui.h"

#include <memory>

#include "base/command_line.h"
#include "base/feature_list.h"
#include "base/strings/strcat.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/webui/cloud_chrome_remote/cloud_chrome_login_handler.h"
#include "chrome/browser/ui/webui/cloud_chrome_remote/worker_origin.h"
#include "chrome/grit/cloud_chrome_remote_resources.h"
#include "chrome/grit/cloud_chrome_remote_resources_map.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/common/bindings_policy.h"
#include "content/public/common/url_constants.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"
#include "ui/webui/webui_util.h"
#include "ui/webui/mojo_web_ui_controller.h"

namespace {

BASE_FEATURE(kCloudChromeRemoteViewer, base::FEATURE_DISABLED_BY_DEFAULT);
constexpr char kCloudChromeRemoteHost[] = "cloud-chrome-remote";
constexpr char kCloudChromeRemoteWorkerOrigin[] =
    "cloud-chrome-remote-worker-origin";

// Launcher mode (decision D6): Cloud browsing is on, and neither the viewer
// feature nor a worker switch pins a worker. The launcher picks the worker,
// always a boat.dev sandbox; the handler checks its exact origin.
bool UseLauncher(content::BrowserContext* browser_context) {
  return !base::FeatureList::IsEnabled(kCloudChromeRemoteViewer) &&
         !base::CommandLine::ForCurrentProcess()->HasSwitch(
             kCloudChromeRemoteWorkerOrigin) &&
         cloud_chrome::IsCloudBrowsingEnabled(
             Profile::FromBrowserContext(browser_context));
}

std::optional<cloud_chrome::remote::WorkerOrigin> ReadWorkerOrigin() {
  const auto* command_line = base::CommandLine::ForCurrentProcess();
  if (!command_line->HasSwitch(kCloudChromeRemoteWorkerOrigin)) {
    return cloud_chrome::remote::WorkerOrigin{};
  }
  return cloud_chrome::remote::ParseWorkerOrigin(
      command_line->GetSwitchValueASCII(kCloudChromeRemoteWorkerOrigin));
}

}  // namespace

WEB_UI_CONTROLLER_TYPE_IMPL(CloudChromeRemoteUI)

CloudChromeRemoteUI::CloudChromeRemoteUI(content::WebUI* web_ui)
    : ui::MojoWebUIController(web_ui) {
  // The trusted chrome:// page receives only this narrow Mojo interface.

  auto* source = content::WebUIDataSource::CreateAndAdd(
      web_ui->GetWebContents()->GetBrowserContext(),
      kCloudChromeRemoteHost);
  webui::SetupWebUIDataSource(source, kCloudChromeRemoteResources,
                             IDR_CLOUD_CHROME_REMOTE_INDEX_HTML);

  using network::mojom::CSPDirectiveName;
  content::BrowserContext* browser_context =
      web_ui->GetWebContents()->GetBrowserContext();
  const bool use_launcher = UseLauncher(browser_context);
  const auto worker = ReadWorkerOrigin();
  source->AddString("cloudWorkerOrigin",
                    use_launcher ? "launcher"
                                 : (worker ? worker->https : "blocked"));
  source->OverrideContentSecurityPolicy(CSPDirectiveName::ScriptSrc,
                                       "script-src 'self' chrome://resources;");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::StyleSrc,
                                       "style-src 'self';");
  if (use_launcher) {
    // The exact worker is known only after the launcher answers.
    std::string connect_src =
        "connect-src https://*.on.boat.dev wss://*.on.boat.dev";
    if (base::CommandLine::ForCurrentProcess()->HasSwitch(
            "cloudchromium-launcher-origin-for-testing")) {
      connect_src += " http://127.0.0.1:* ws://127.0.0.1:*";
    }
    source->OverrideContentSecurityPolicy(CSPDirectiveName::ConnectSrc,
                                         connect_src + ";");
  } else if (!worker) {
    source->OverrideContentSecurityPolicy(CSPDirectiveName::ConnectSrc,
                                         "connect-src 'none';");
  } else if (worker->https.empty()) {
    source->OverrideContentSecurityPolicy(
        CSPDirectiveName::ConnectSrc,
        "connect-src http://127.0.0.1:* ws://127.0.0.1:*;");
  } else {
    source->OverrideContentSecurityPolicy(
        CSPDirectiveName::ConnectSrc,
        base::StrCat({"connect-src ", worker->https, " ", worker->wss, ";"}));
  }
  source->OverrideContentSecurityPolicy(CSPDirectiveName::FrameSrc,
                                       "frame-src 'none';");
  source->OverrideContentSecurityPolicy(CSPDirectiveName::FormAction,
                                       "form-action 'none';");
}

CloudChromeRemoteUI::~CloudChromeRemoteUI() = default;

void CloudChromeRemoteUI::BindInterface(
    mojo::PendingReceiver<cloud_chrome::remote::mojom::PageHandlerFactory> receiver) {
  factory_receiver_.reset();
  factory_receiver_.Bind(std::move(receiver));
}

void CloudChromeRemoteUI::CreatePageHandler(
    mojo::PendingReceiver<cloud_chrome::remote::mojom::PageHandler> receiver) {
  login_handler_ = std::make_unique<cloud_chrome::remote::CloudChromeLoginHandler>(
      web_ui(), std::move(receiver));
}

bool CloudChromeRemoteUI::IsJavascriptErrorReportingEnabled() {
  return false;
}

CloudChromeRemoteUIConfig::CloudChromeRemoteUIConfig()
    : DefaultWebUIConfig(content::kChromeUIScheme, kCloudChromeRemoteHost) {}

bool CloudChromeRemoteUIConfig::IsWebUIEnabled(
    content::BrowserContext* browser_context) {
  if (browser_context->IsOffTheRecord()) {
    return false;
  }
  return UseLauncher(browser_context) ||
         (base::FeatureList::IsEnabled(kCloudChromeRemoteViewer) &&
          ReadWorkerOrigin().has_value());
}
