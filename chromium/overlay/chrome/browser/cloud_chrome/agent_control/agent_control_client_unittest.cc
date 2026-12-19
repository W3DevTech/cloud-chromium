// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/agent_control_client.h"

#include <string>
#include <vector>

#include "base/json/json_reader.h"
#include "base/test/task_environment.h"
#include "base/values.h"
#include "net/http/http_status_code.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/weak_wrapper_shared_url_loader_factory.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "services/network/test/test_url_loader_factory.h"
#include "services/network/test/test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::agent_control {
namespace {

class RecordingObserver : public AgentControlClientObserver {
 public:
  void OnControlView(ControlView view, ViewSource source) override {
    views.push_back(std::move(view));
    sources.push_back(source);
  }
  void OnRequestFinished(RequestKind kind, const std::u16string& error) override {
    finished.push_back({kind, error});
  }
  void OnConnectionLost() override { lost = true; }

  std::vector<ControlView> views;
  std::vector<ViewSource> sources;
  std::vector<std::pair<RequestKind, std::u16string>> finished;
  bool lost = false;
};

std::string ViewJson(uint64_t sequence, const char* phase,
                     uint64_t epoch = 4) {
  return R"({"controlView":{"spaceId":"space-1","phase":")" +
         std::string(phase) + R"(","sequence":)" + std::to_string(sequence) +
         R"(,"leaseEpoch":)" + std::to_string(epoch) +
         R"(,"runtimeGeneration":2,"inFlight":0,"clickWasInFlight":false,)"
         R"("snapshotRequired":false,"pausedTaskIds":[],"updatedAtMs":1},)"
         R"("watched":true})";
}

class AgentControlClientTest : public testing::Test {
 protected:
  AgentControlClientTest()
      : shared_factory_(
            base::MakeRefCounted<network::WeakWrapperSharedURLLoaderFactory>(
                &factory_)) {
    AgentControlClient::Config config;
    config.origin = GURL("http://127.0.0.1:4100/");
    config.bearer = "session-token-for-tests";
    config.space_id = "space-1";
    config.viewer_id = "window-1";
    client_ = std::make_unique<AgentControlClient>(config, shared_factory_,
                                                   &observer_);
  }

  // The body of a pending request as a dictionary.
  base::DictValue BodyOf(size_t index) {
    auto* pending = factory_.GetPendingRequest(index);
    EXPECT_TRUE(pending);
    auto parsed = base::JSONReader::ReadDict(
        network::GetUploadData(pending->request), base::JSON_PARSE_RFC);
    EXPECT_TRUE(parsed.has_value());
    return parsed ? std::move(*parsed) : base::DictValue();
  }

  // Finds the pending request whose body names `key`, or -1.
  int Find(const std::string& path, const std::string& key,
           bool want_present = true) {
    task_environment_.RunUntilIdle();
    auto* pending = factory_.pending_requests();
    for (size_t i = 0; i < pending->size(); ++i) {
      if ((*pending)[i].request.url.path() != path) {
        continue;
      }
      if (BodyOf(i).Find(key) != nullptr == want_present) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }

  void Respond(int index, const std::string& body, net::HttpStatusCode status = net::HTTP_OK) {
    auto* pending = factory_.GetPendingRequest(static_cast<size_t>(index));
    ASSERT_TRUE(pending);
    factory_.SimulateResponseWithoutRemovingFromPendingList(
        pending, network::CreateURLResponseHead(status), body,
        network::URLLoaderCompletionStatus(net::OK));
    factory_.pending_requests()->erase(factory_.pending_requests()->begin() + index);
    task_environment_.RunUntilIdle();
  }

  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  network::TestURLLoaderFactory factory_;
  scoped_refptr<network::WeakWrapperSharedURLLoaderFactory> shared_factory_;
  RecordingObserver observer_;
  std::unique_ptr<AgentControlClient> client_;
};

TEST_F(AgentControlClientTest, StartsWithAPlainReadWithTheBearerSession) {
  client_->Start();
  task_environment_.RunUntilIdle();
  ASSERT_EQ(factory_.NumPending(), 1);
  const auto& request = factory_.GetPendingRequest(0)->request;
  EXPECT_EQ(request.url.spec(), "http://127.0.0.1:4100/product/control/view");
  EXPECT_EQ(request.method, "POST");
  EXPECT_EQ(request.headers.GetHeader("Authorization"),
            "Bearer session-token-for-tests");
  const base::DictValue body = BodyOf(0);
  EXPECT_EQ(*body.FindString("spaceId"), "space-1");
  // The first read does not wait.
  EXPECT_EQ(body.Find("sinceSequence"), nullptr);
  EXPECT_EQ(body.Find("waitMs"), nullptr);
}

TEST_F(AgentControlClientTest, FollowsWithALongPollAfterTheSequenceItSaw) {
  client_->Start();
  task_environment_.RunUntilIdle();
  Respond(0, ViewJson(17, "agent"));
  ASSERT_EQ(observer_.views.size(), 1u);
  EXPECT_EQ(observer_.views[0].phase, Phase::kAgent);
  EXPECT_EQ(observer_.sources[0], ViewSource::kPoll);
  task_environment_.FastForwardBy(base::Milliseconds(1));
  ASSERT_EQ(factory_.NumPending(), 1);
  const base::DictValue body = BodyOf(0);
  EXPECT_EQ(body.FindDouble("sinceSequence"), 17);
  EXPECT_EQ(body.FindDouble("waitMs"), 20000);
}

TEST_F(AgentControlClientTest, ABrokenPollIsRetriedWithABackoffAndKeepsTheView) {
  client_->Start();
  task_environment_.RunUntilIdle();
  Respond(0, "", net::HTTP_BAD_GATEWAY);
  EXPECT_TRUE(observer_.views.empty());
  EXPECT_FALSE(observer_.lost);
  EXPECT_EQ(factory_.NumPending(), 0);
  task_environment_.FastForwardBy(base::Seconds(1));
  EXPECT_EQ(factory_.NumPending(), 1);
}

TEST_F(AgentControlClientTest, RefusedSessionStopsPolling) {
  client_->Start();
  task_environment_.RunUntilIdle();
  Respond(0, R"({"errorCode":"NOT_AUTHORIZED"})", net::HTTP_FORBIDDEN);
  EXPECT_TRUE(observer_.lost);
  task_environment_.FastForwardBy(base::Seconds(30));
  EXPECT_EQ(factory_.NumPending(), 0);
}

TEST_F(AgentControlClientTest, AViewOfAnotherSpaceIsIgnored) {
  client_->Start();
  task_environment_.RunUntilIdle();
  std::string body = ViewJson(3, "agent");
  body.replace(body.find("space-1"), 7, "space-2");
  Respond(0, body);
  EXPECT_TRUE(observer_.views.empty());
}

TEST_F(AgentControlClientTest, TakeoverSendsTheEpochAndTheTransitionId) {
  client_->Start();
  task_environment_.RunUntilIdle();
  Respond(0, ViewJson(5, "agent", /*epoch=*/9));
  task_environment_.FastForwardBy(base::Milliseconds(1));  // Next long poll is pending.

  client_->RequestTakeover();
  const int index = Find("/product/control", "operation");
  ASSERT_GE(index, 0);
  const base::DictValue body = BodyOf(index);
  EXPECT_EQ(*body.FindString("operation"), "takeover");
  EXPECT_EQ(*body.FindString("spaceId"), "space-1");
  EXPECT_EQ(body.FindDouble("expectedEpoch"), 9);
  EXPECT_EQ(body.FindDouble("expectedRuntimeGeneration"), 2);
  EXPECT_FALSE(body.FindString("transitionId")->empty());

  Respond(index, ViewJson(6, "takeover_requested", 10));
  ASSERT_EQ(observer_.finished.size(), 1u);
  EXPECT_EQ(observer_.finished[0].first, RequestKind::kTakeover);
  EXPECT_TRUE(observer_.finished[0].second.empty());
  EXPECT_EQ(observer_.views.back().phase, Phase::kTakeoverRequested);
  EXPECT_EQ(observer_.sources.back(), ViewSource::kRequest);
}

TEST_F(AgentControlClientTest, PendingAnswerIsRepeatedWithTheSameTransition) {
  client_->RequestTakeover();
  int index = Find("/product/control", "operation");
  ASSERT_GE(index, 0);
  const std::string transition = *BodyOf(index).FindString("transitionId");
  Respond(index, R"({"status":"pending","reason":"agent_action_in_flight",)" +
                     ViewJson(7, "click_in_flight").substr(1),
          net::HTTP_ACCEPTED);
  EXPECT_TRUE(observer_.finished.empty());
  EXPECT_EQ(observer_.views.back().phase, Phase::kClickInFlight);

  task_environment_.FastForwardBy(AgentControlClient::kRetryPending);
  index = Find("/product/control", "operation");
  ASSERT_GE(index, 0);
  EXPECT_EQ(*BodyOf(index).FindString("transitionId"), transition);
  Respond(index, ViewJson(8, "person"));
  ASSERT_EQ(observer_.finished.size(), 1u);
  EXPECT_TRUE(observer_.finished[0].second.empty());
  EXPECT_EQ(observer_.views.back().phase, Phase::kPerson);
}

TEST_F(AgentControlClientTest, GivesUpOnAnActionThatNeverEnds) {
  client_->RequestTakeover();
  for (int i = 0; i < AgentControlClient::kMaxPendingRetries; ++i) {
    const int index = Find("/product/control", "operation");
    ASSERT_GE(index, 0) << i;
    Respond(index, ViewJson(7, "click_in_flight"), net::HTTP_ACCEPTED);
    task_environment_.FastForwardBy(AgentControlClient::kRetryPending);
  }
  ASSERT_EQ(observer_.finished.size(), 1u);
  EXPECT_FALSE(observer_.finished[0].second.empty());
}

TEST_F(AgentControlClientTest, ARefusedRequestReportsWhy) {
  client_->RequestHandBack();
  int index = Find("/product/control", "operation");
  ASSERT_GE(index, 0);
  EXPECT_EQ(*BodyOf(index).FindString("operation"), "handback");
  Respond(index, R"({"errorCode":"LEASE_STALE"})", net::HTTP_CONFLICT);
  ASSERT_EQ(observer_.finished.size(), 1u);
  EXPECT_EQ(observer_.finished[0].first, RequestKind::kHandBack);
  EXPECT_NE(observer_.finished[0].second.find(u"control changed"),
            std::u16string::npos);

  client_->RequestStop();
  index = Find("/product/control", "operation");
  ASSERT_GE(index, 0);
  EXPECT_EQ(*BodyOf(index).FindString("operation"), "stop");
  Respond(index, "", net::HTTP_FORBIDDEN);
  EXPECT_NE(observer_.finished[1].second.find(u"not allowed"),
            std::u16string::npos);
}

TEST_F(AgentControlClientTest, AStopOutranksARequestThatIsQueued) {
  client_->RequestTakeover();
  client_->RequestHandBack();
  client_->RequestStop();
  int index = Find("/product/control", "operation");
  ASSERT_GE(index, 0);
  EXPECT_EQ(*BodyOf(index).FindString("operation"), "takeover");
  Respond(index, ViewJson(2, "takeover_requested"));
  index = Find("/product/control", "operation");
  ASSERT_GE(index, 0);
  EXPECT_EQ(*BodyOf(index).FindString("operation"), "stop");
}

TEST_F(AgentControlClientTest, WindowReportGoesOutAtOnceWithoutWaiting) {
  client_->Start();
  task_environment_.RunUntilIdle();
  Respond(0, ViewJson(5, "agent"));
  task_environment_.FastForwardBy(base::Milliseconds(1));  // Long poll pending.

  client_->ReportWindow(/*watching=*/true, /*reduced_motion=*/false);
  const int index = Find("/product/control/view", "watching");
  ASSERT_GE(index, 0);
  const base::DictValue body = BodyOf(index);
  EXPECT_EQ(body.FindBool("watching"), true);
  EXPECT_EQ(body.FindBool("reducedMotion"), false);
  EXPECT_EQ(*body.FindString("viewerId"), "window-1");
  // A report is not a wait.
  EXPECT_EQ(body.Find("waitMs"), nullptr);
  EXPECT_EQ(body.Find("presentedActionId"), nullptr);
}

TEST_F(AgentControlClientTest, PresentedActionIsReportedAndReportsAreCoalesced) {
  client_->ReportWindow(true, false);
  // These two wait for the first one.
  client_->ReportWindow(false, true);
  client_->ReportPresented("req-9");
  int index = Find("/product/control/view", "watching");
  ASSERT_GE(index, 0);
  EXPECT_EQ(BodyOf(index).FindBool("watching"), true);
  Respond(index, ViewJson(5, "agent"));
  index = Find("/product/control/view", "presentedActionId");
  ASSERT_GE(index, 0);
  const base::DictValue second = BodyOf(index);
  EXPECT_EQ(*second.FindString("presentedActionId"), "req-9");
  EXPECT_EQ(second.FindBool("watching"), false);
  EXPECT_EQ(second.FindBool("reducedMotion"), true);
}

}  // namespace
}  // namespace cloud_chrome::agent_control
