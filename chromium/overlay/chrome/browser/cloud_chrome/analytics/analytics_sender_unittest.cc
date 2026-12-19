// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_sender.h"

#include <optional>
#include <string>

#include "base/test/task_environment.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_allowlist.h"
#include "net/base/load_flags.h"
#include "net/http/http_status_code.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/weak_wrapper_shared_url_loader_factory.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "services/network/test/test_url_loader_factory.h"
#include "services/network/test/test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::analytics {
namespace {

constexpr char kUrlSpec[] = "https://launcher.example.test/api/analytics/events/";

GURL Url() {
  return GURL(kUrlSpec);
}

class AnalyticsSenderTest : public testing::Test {
 protected:
  AnalyticsSenderTest()
      : shared_factory_(
            base::MakeRefCounted<network::WeakWrapperSharedURLLoaderFactory>(
                &factory_)) {}

  void Respond(net::HttpStatusCode status) {
    task_environment_.RunUntilIdle();
    ASSERT_EQ(factory_.NumPending(), 1);
    auto* pending = factory_.GetPendingRequest(0);
    factory_.SimulateResponseWithoutRemovingFromPendingList(
        pending, network::CreateURLResponseHead(status), "{}",
        network::URLLoaderCompletionStatus(net::OK));
    factory_.pending_requests()->clear();
    task_environment_.RunUntilIdle();
  }

  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  network::TestURLLoaderFactory factory_;
  scoped_refptr<network::WeakWrapperSharedURLLoaderFactory> shared_factory_;
};

TEST_F(AnalyticsSenderTest, SendsOneAnonymousPostAndNothingElse) {
  AnalyticsSender sender(shared_factory_, Url());
  std::optional<SendOutcome> outcome;
  sender.Send(R"({"id":"x"})", base::BindOnce([](std::optional<SendOutcome>* out,
                                                 SendOutcome value) { *out = value; },
                                              &outcome));
  task_environment_.RunUntilIdle();
  ASSERT_EQ(factory_.NumPending(), 1);
  const network::ResourceRequest& request = factory_.GetPendingRequest(0)->request;
  EXPECT_EQ(request.url, Url());
  EXPECT_EQ(request.method, "POST");
  EXPECT_EQ(network::GetUploadData(request), R"({"id":"x"})");
  EXPECT_EQ(request.credentials_mode, network::mojom::CredentialsMode::kOmit);
  EXPECT_EQ(request.redirect_mode, network::mojom::RedirectMode::kError);
  EXPECT_EQ(request.referrer_policy, net::ReferrerPolicy::NO_REFERRER);
  EXPECT_FALSE(request.referrer.is_valid() && !request.referrer.is_empty());
  EXPECT_TRUE(request.load_flags & net::LOAD_DISABLE_CACHE);
  EXPECT_TRUE(request.load_flags & net::LOAD_DO_NOT_SAVE_COOKIES);
  // The context marker and the content type are the only headers set here.
  EXPECT_EQ(request.headers.GetHeader(kContextHeader), "user");
  for (const char* header : {"Authorization", "Cookie", "Origin", "Referer",
                             "X-Forwarded-For", "X-Real-IP", "Forwarded"}) {
    EXPECT_FALSE(request.headers.HasHeader(header)) << header;
  }
  EXPECT_TRUE(sender.busy());
  Respond(net::HTTP_ACCEPTED);
  EXPECT_EQ(outcome, SendOutcome::kSent);
  EXPECT_FALSE(sender.busy());
}

TEST_F(AnalyticsSenderTest, OutcomesFollowTheStatus) {
  struct Case {
    net::HttpStatusCode status;
    SendOutcome outcome;
  };
  for (const Case& test : {Case{net::HTTP_OK, SendOutcome::kSent},
                           Case{net::HTTP_ACCEPTED, SendOutcome::kSent},
                           Case{net::HTTP_BAD_REQUEST, SendOutcome::kRejected},
                           Case{net::HTTP_REQUEST_ENTITY_TOO_LARGE,
                                SendOutcome::kRejected},
                           Case{net::HTTP_UNSUPPORTED_MEDIA_TYPE,
                                SendOutcome::kRejected},
                           Case{net::HTTP_TOO_MANY_REQUESTS,
                                SendOutcome::kRateLimited},
                           Case{net::HTTP_INTERNAL_SERVER_ERROR,
                                SendOutcome::kFailed},
                           Case{net::HTTP_BAD_GATEWAY, SendOutcome::kFailed},
                           Case{net::HTTP_FOUND, SendOutcome::kFailed}}) {
    AnalyticsSender sender(shared_factory_, Url());
    std::optional<SendOutcome> outcome;
    sender.Send("{}", base::BindOnce([](std::optional<SendOutcome>* out,
                                        SendOutcome value) { *out = value; },
                                     &outcome));
    Respond(test.status);
    EXPECT_EQ(outcome, test.outcome) << test.status;
  }
}

TEST_F(AnalyticsSenderTest, ANetworkErrorIsAFailureAndNotRepeated) {
  AnalyticsSender sender(shared_factory_, Url());
  std::optional<SendOutcome> outcome;
  sender.Send("{}", base::BindOnce([](std::optional<SendOutcome>* out,
                                      SendOutcome value) { *out = value; },
                                   &outcome));
  task_environment_.RunUntilIdle();
  factory_.SimulateResponseForPendingRequest(
      Url(), network::URLLoaderCompletionStatus(net::ERR_CONNECTION_REFUSED),
      network::CreateURLResponseHead(net::HTTP_OK), "");
  task_environment_.RunUntilIdle();
  EXPECT_EQ(outcome, SendOutcome::kFailed);
  // Nothing was sent a second time.
  task_environment_.FastForwardBy(base::Hours(1));
  EXPECT_EQ(factory_.NumPending(), 0);
}

TEST_F(AnalyticsSenderTest, ADestinationThatIsNotTheIngestPathIsRefused) {
  for (const char* bad :
       {"https://launcher.example.test/api/installs/",
        "https://launcher.example.test/api/analytics/events",
        "https://launcher.example.test/api/analytics/events/?a=b",
        "http://launcher.example.test/api/analytics/events/",
        "https://u:p@launcher.example.test/api/analytics/events/",
        "https://us.i.posthog.com/batch/", ""}) {
    AnalyticsSender sender(shared_factory_, GURL(bad));
    EXPECT_FALSE(sender.url().is_valid()) << bad;
    std::optional<SendOutcome> outcome;
    sender.Send("{}", base::BindOnce([](std::optional<SendOutcome>* out,
                                        SendOutcome value) { *out = value; },
                                     &outcome));
    EXPECT_EQ(outcome, SendOutcome::kRefused) << bad;
    task_environment_.RunUntilIdle();
    EXPECT_EQ(factory_.NumPending(), 0) << bad;
  }
}

TEST_F(AnalyticsSenderTest, ABodyOverTheServersLimitIsNeverSent) {
  AnalyticsSender sender(shared_factory_, Url());
  std::optional<SendOutcome> outcome;
  sender.Send(std::string(kMaxBodyBytes + 1, 'x'),
              base::BindOnce([](std::optional<SendOutcome>* out,
                                SendOutcome value) { *out = value; },
                             &outcome));
  EXPECT_EQ(outcome, SendOutcome::kRefused);
  task_environment_.RunUntilIdle();
  EXPECT_EQ(factory_.NumPending(), 0);
}

TEST_F(AnalyticsSenderTest, OneRequestAtATimeAndCancelCallsBackNever) {
  AnalyticsSender sender(shared_factory_, Url());
  std::optional<SendOutcome> first;
  std::optional<SendOutcome> second;
  sender.Send("{}", base::BindOnce([](std::optional<SendOutcome>* out,
                                      SendOutcome value) { *out = value; },
                                   &first));
  sender.Send("{}", base::BindOnce([](std::optional<SendOutcome>* out,
                                      SendOutcome value) { *out = value; },
                                   &second));
  EXPECT_EQ(second, SendOutcome::kRefused);
  task_environment_.RunUntilIdle();
  EXPECT_EQ(factory_.NumPending(), 1);
  sender.Cancel();
  EXPECT_FALSE(sender.busy());
  task_environment_.RunUntilIdle();
  EXPECT_FALSE(first.has_value());
}

}  // namespace
}  // namespace cloud_chrome::analytics
