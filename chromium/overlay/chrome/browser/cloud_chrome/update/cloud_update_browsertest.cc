// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <array>
#include <memory>
#include <string>

#include "base/base64.h"
#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/run_loop.h"
#include "base/scoped_observation.h"
#include "base/test/run_until.h"
#include "base/threading/thread_restrictions.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/cloud_chrome/update/cloud_update_service.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/toolbar/app_menu_icon_controller.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "content/public/test/browser_test.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "third_party/boringssl/src/include/openssl/curve25519.h"

namespace cloud_chrome::update {
namespace {

using State = CloudUpdateService::State;

constexpr char kCommit[] = "0123456789abcdef0123456789abcdef01234567";

class IconDelegate : public AppMenuIconController::Delegate {
 public:
  void UpdateTypeAndSeverity(
      AppMenuIconController::TypeAndSeverity type_and_severity) override {}
};

// Serves update-<platform>.json(.sig) like GitHub's latest/download URLs.
class CloudUpdateBrowserTest : public InProcessBrowserTest {
 protected:
  // What the stand-in serves, and the release this build claims to be.
  virtual std::string ServedTag() { return "v2026-12-18"; }
  virtual bool CorruptSignature() { return false; }
  virtual bool WriteReleaseFile() { return true; }
  virtual void AddSwitches(base::CommandLine* command_line) {}

  void SetUpCommandLine(base::CommandLine* command_line) override {
    std::array<uint8_t, 32> seed;
    seed.fill(9);
    ED25519_keypair_from_seed(public_key_.data(), private_key_.data(),
                              seed.data());

    const std::string platform(CurrentUpdatePlatform());
    const std::string tag = ServedTag();
    manifest_ =
        "{\"schema\":1,\"tag\":\"" + tag + "\",\"platform\":\"" + platform +
        "\",\"url\":\"https://github.com/W3DevTech/cloud-chromium/releases/"
        "download/" +
        tag + "/cloud-chromium-" + tag + "-" + platform +
        ".zip\",\"size\":100,\"sha256\":\"" + std::string(64, 'b') +
        "\",\"minimumTag\":null,\"notes\":\"https://github.com/W3DevTech/"
        "cloud-chromium/releases/tag/" +
        tag + "\"}\n";
    std::array<uint8_t, 64> signature;
    ASSERT_TRUE(ED25519_sign(signature.data(),
                             reinterpret_cast<const uint8_t*>(manifest_.data()),
                             manifest_.size(), private_key_.data()));
    if (CorruptSignature()) {
      signature[0] ^= 1;
    }
    signature_ = base::Base64Encode(signature);

    embedded_test_server()->RegisterRequestHandler(base::BindRepeating(
        &CloudUpdateBrowserTest::Serve, base::Unretained(this)));
    ASSERT_TRUE(embedded_test_server()->InitializeAndListen());

    base::ScopedAllowBlockingForTesting allow_blocking;
    ASSERT_TRUE(temp_dir_.CreateUniqueTempDir());
    const base::FilePath release_file =
        temp_dir_.GetPath().AppendASCII("cloudchromium-release.json");
    if (WriteReleaseFile()) {
      ASSERT_TRUE(base::WriteFile(
          release_file, "{\"tag\":\"v2026-12-17\",\"commit\":\"" +
                            std::string(kCommit) + "\",\"platform\":\"" +
                            platform + "\"}\n"));
    }
    command_line->AppendSwitchPath(
        "cloudchromium-update-release-file-for-testing", release_file);
    command_line->AppendSwitchASCII(
        "cloudchromium-update-base-url-for-testing",
        embedded_test_server()->GetURL("/latest/").spec());
    command_line->AppendSwitchASCII(
        "cloudchromium-update-public-key-for-testing",
        base::Base64Encode(public_key_));
    AddSwitches(command_line);
  }

  void SetUpOnMainThread() override {
    embedded_test_server()->StartAcceptingConnections();
    InProcessBrowserTest::SetUpOnMainThread();
  }

  std::unique_ptr<net::test_server::HttpResponse> Serve(
      const net::test_server::HttpRequest& request) {
    const std::string base =
        "/latest/update-" + std::string(CurrentUpdatePlatform()) + ".json";
    auto response = std::make_unique<net::test_server::BasicHttpResponse>();
    if (request.relative_url == base) {
      response->set_content(manifest_);
    } else if (request.relative_url == base + ".sig") {
      response->set_content(signature_);
    } else {
      response->set_code(net::HTTP_NOT_FOUND);
    }
    return response;
  }

  CloudUpdateService* service() { return CloudUpdateService::Get(); }

  bool WaitForState(State state) {
    return base::test::RunUntil(
        [&] { return service() && service()->status().state == state; });
  }

  std::array<uint8_t, 32> public_key_;
  std::array<uint8_t, 64> private_key_;
  std::string manifest_;
  std::string signature_;
  base::ScopedTempDir temp_dir_;
};

IN_PROC_BROWSER_TEST_F(CloudUpdateBrowserTest, NewerReleaseIsOffered) {
  if (CurrentUpdatePlatform().empty()) {
    GTEST_SKIP() << "Updates are not published for this platform";
  }
  ASSERT_TRUE(WaitForState(State::kUpdateAvailable))
      << service()->status().error;
  EXPECT_EQ(service()->status().current_tag, "v2026-12-17");
  EXPECT_EQ(service()->status().available_tag, "v2026-12-18");

  // The app menu shows the update badge.
  IconDelegate delegate;
  AppMenuIconController icon(browser()->GetProfile(), &delegate);
  EXPECT_EQ(icon.GetTypeAndSeverity().type,
            AppMenuIconController::IconType::kUpgradeNotification);

  // Its menu item opens the release page.
  ASSERT_TRUE(chrome::IsCommandEnabled(browser(), IDC_CLOUDCHROMIUM_UPDATE));
  const int tabs_before = browser()->tab_strip_model()->count();
  chrome::ExecuteCommand(browser(), IDC_CLOUDCHROMIUM_UPDATE);
  EXPECT_EQ(browser()->tab_strip_model()->count(), tabs_before + 1);
  EXPECT_EQ(browser()
                ->tab_strip_model()
                ->GetActiveWebContents()
                ->GetVisibleURL()
                .spec(),
            "https://github.com/W3DevTech/cloud-chromium/releases/tag/"
            "v2026-12-18");
}

class CloudUpdateSameReleaseBrowserTest : public CloudUpdateBrowserTest {
 protected:
  std::string ServedTag() override { return "v2026-12-17"; }
};

IN_PROC_BROWSER_TEST_F(CloudUpdateSameReleaseBrowserTest, ReportsUpToDate) {
  if (CurrentUpdatePlatform().empty()) {
    GTEST_SKIP() << "Updates are not published for this platform";
  }
  ASSERT_TRUE(WaitForState(State::kUpToDate)) << service()->status().error;
  IconDelegate delegate;
  AppMenuIconController icon(browser()->GetProfile(), &delegate);
  EXPECT_NE(icon.GetTypeAndSeverity().type,
            AppMenuIconController::IconType::kUpgradeNotification);
}

class CloudUpdateBadSignatureBrowserTest : public CloudUpdateBrowserTest {
 protected:
  bool CorruptSignature() override { return true; }
};

IN_PROC_BROWSER_TEST_F(CloudUpdateBadSignatureBrowserTest,
                       RejectsTheManifest) {
  if (CurrentUpdatePlatform().empty()) {
    GTEST_SKIP() << "Updates are not published for this platform";
  }
  ASSERT_TRUE(WaitForState(State::kError));
  EXPECT_EQ(service()->status().error,
            "The update manifest's signature is not valid.");
  EXPECT_FALSE(service()->IsUpdateAvailable());
}

class CloudUpdateNoReleaseBrowserTest : public CloudUpdateBrowserTest {
 protected:
  bool WriteReleaseFile() override { return false; }
};

IN_PROC_BROWSER_TEST_F(CloudUpdateNoReleaseBrowserTest, StaysOff) {
  ASSERT_TRUE(WaitForState(State::kOff));
  EXPECT_TRUE(service()->status().current_tag.empty());
}

class CloudUpdateAutomationBrowserTest : public CloudUpdateBrowserTest {
 protected:
  void AddSwitches(base::CommandLine* command_line) override {
    command_line->AppendSwitch("enable-automation");
  }
};

IN_PROC_BROWSER_TEST_F(CloudUpdateAutomationBrowserTest,
                       AutomatedLaunchesNeverCheck) {
  ASSERT_TRUE(WaitForState(State::kOff));
  EXPECT_EQ(service()->status().off_reason,
            "Off for automated launches (--enable-automation).");
}

}  // namespace
}  // namespace cloud_chrome::update
