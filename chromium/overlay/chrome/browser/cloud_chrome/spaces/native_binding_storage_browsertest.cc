// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Browser tests for how the native Space bindings' channel tokens are stored:
// OSCrypt-encrypted in Local State, with a binding saved by an older build
// (plain text token) migrated on the first start.
//
// A three-step chain across restarts:
//   PRE_PRE_ seeds Local State the way an older build left it,
//   PRE_      starts, migrates and checks the saved form,
//   main      starts again and reads the encrypted form back.

#include <string>

#include "base/base64.h"
#include "base/test/run_until.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/global_features.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "components/prefs/pref_service.h"
#include "content/public/test/browser_test.h"

namespace cloud_chrome::spaces {
namespace {

constexpr char kLocalSpacesPref[] = "cloud_chrome.local_spaces";
constexpr char kBindingsPref[] = "cloud_chrome.native_space_bindings";
constexpr char kLocalSpaceId[] = "local-5c1b3a52-6a0e-4f0a-8d0e-2b1c6d7e8f90";
constexpr char kProductSpaceId[] = "product-space-1";
constexpr char kChannelToken[] =
    "channel-token-0123456789abcdefghijklmnopqrstuvwxyz";

class NativeBindingStorageBrowserTest : public InProcessBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }

  SpaceBrowserService* service() {
    return g_browser_process->GetFeatures()->space_browser_service();
  }

  // The one saved binding, as Local State holds it.
  const base::DictValue& SavedBinding() {
    const base::ListValue& list =
        g_browser_process->local_state()->GetList(kBindingsPref);
    EXPECT_EQ(1u, list.size());
    return list.front().GetDict();
  }

  void ExpectEncryptedOnDisk() {
    ASSERT_TRUE(base::test::RunUntil([&] {
      const base::ListValue& list =
          g_browser_process->local_state()->GetList(kBindingsPref);
      return list.size() == 1 &&
             list.front().GetDict().FindString("channelTokenEncrypted");
    }));
    const base::DictValue& saved = SavedBinding();
    EXPECT_EQ(nullptr, saved.FindString("channelToken"));
    const std::string* encrypted = saved.FindString("channelTokenEncrypted");
    ASSERT_TRUE(encrypted);
    std::string raw;
    ASSERT_TRUE(base::Base64Decode(*encrypted, &raw));
    EXPECT_EQ(std::string::npos, encrypted->find(kChannelToken));
    EXPECT_EQ(std::string::npos, raw.find(kChannelToken));
  }

  void ExpectBindingLoaded() {
    ASSERT_TRUE(base::test::RunUntil([&] {
      return service()->GetNativeSpaceBinding(kLocalSpaceId).has_value();
    }));
    const auto binding = service()->GetNativeSpaceBinding(kLocalSpaceId);
    EXPECT_EQ(kChannelToken, binding->channel_token);
    EXPECT_EQ(kProductSpaceId, binding->product_space_id);
    EXPECT_EQ(3u, binding->runtime_generation);
  }
};

IN_PROC_BROWSER_TEST_F(NativeBindingStorageBrowserTest,
                       PRE_PRE_ChannelTokenIsEncryptedAndReadBack) {
  PrefService* local_state = g_browser_process->local_state();
  local_state->SetList(
      kLocalSpacesPref,
      base::ListValue().Append(
          base::DictValue().Set("id", kLocalSpaceId).Set("name", "Seeded")));
  // What a build before this change saved: the token in plain text.
  local_state->SetList(
      kBindingsPref,
      base::ListValue().Append(base::DictValue()
                                   .Set("localSpaceId", kLocalSpaceId)
                                   .Set("productSpaceId", kProductSpaceId)
                                   .Set("profileRef", "profile-ref-1")
                                   .Set("channelToken", kChannelToken)
                                   .Set("nativeInstanceId", "native-1")
                                   .Set("runtimeGeneration", 3)));
  local_state->CommitPendingWrite();
}

IN_PROC_BROWSER_TEST_F(NativeBindingStorageBrowserTest,
                       PRE_ChannelTokenIsEncryptedAndReadBack) {
  // The old binding still works, and is rewritten encrypted at startup.
  ExpectBindingLoaded();
  ExpectEncryptedOnDisk();
  g_browser_process->local_state()->CommitPendingWrite();
}

IN_PROC_BROWSER_TEST_F(NativeBindingStorageBrowserTest,
                       ChannelTokenIsEncryptedAndReadBack) {
  ExpectBindingLoaded();
  ExpectEncryptedOnDisk();
}

}  // namespace
}  // namespace cloud_chrome::spaces
