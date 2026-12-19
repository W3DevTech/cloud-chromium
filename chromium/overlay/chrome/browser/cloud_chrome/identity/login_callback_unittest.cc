// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/identity/login_callback.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::identity {

TEST(LoginCallbackTest, ParsesSingleUseAuthorizationCallback) {
  const auto callback = ParseLoginCallbackRequest(
      "GET /callback?code=one%20time&state=state-123&iss=https%3A%2F%2Fissuer.test%2Fdex HTTP/1.1",
      "127.0.0.1:49152", "state-123");
  ASSERT_TRUE(callback);
  EXPECT_EQ(callback->code, "one time");
  EXPECT_EQ(callback->state, "state-123");
  ASSERT_TRUE(callback->issuer);
  EXPECT_EQ(*callback->issuer, "https://issuer.test/dex");
}

TEST(LoginCallbackTest, RejectsWrongStateHostAndPath) {
  EXPECT_FALSE(ParseLoginCallbackRequest(
      "GET /callback?code=secret&state=other HTTP/1.1",
      "127.0.0.1:49152", "state-123"));
  EXPECT_FALSE(ParseLoginCallbackRequest(
      "GET /callback?code=secret&state=state-123 HTTP/1.1",
      "localhost:49152", "state-123"));
  EXPECT_FALSE(ParseLoginCallbackRequest(
      "GET /other?code=secret&state=state-123 HTTP/1.1",
      "127.0.0.1:49152", "state-123"));
}

TEST(LoginCallbackTest, RejectsDuplicatesAndUnknownKeys) {
  EXPECT_FALSE(ParseLoginCallbackRequest(
      "GET /callback?code=a&code=b&state=state-123 HTTP/1.1",
      "127.0.0.1:49152", "state-123"));
  EXPECT_FALSE(ParseLoginCallbackRequest(
      "GET /callback?code=a&state=state-123&iss=one&iss=two HTTP/1.1",
      "127.0.0.1:49152", "state-123"));
}

TEST(LoginCallbackTest, ReportsDeclinedSignInWithoutSurfacingProviderText) {
  const auto callback = ParseLoginCallbackRequest(
      "GET /callback?error=access_denied&error_description=Sensitive+text&state=state-123 HTTP/1.1",
      "127.0.0.1:49152", "state-123");
  ASSERT_TRUE(callback);
  EXPECT_TRUE(callback->code.empty());
  EXPECT_EQ(callback->error, "access_denied");
}

}  // namespace cloud_chrome::identity
