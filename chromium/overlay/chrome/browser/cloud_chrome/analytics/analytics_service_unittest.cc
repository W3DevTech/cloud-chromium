// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_service.h"

#include <set>
#include <string>
#include <vector>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/test/task_environment.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_allowlist.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_batch.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_consent.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "components/prefs/testing_pref_service.h"
#include "net/http/http_status_code.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/weak_wrapper_shared_url_loader_factory.h"
#include "services/network/test/test_url_loader_factory.h"
#include "services/network/test/test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::analytics {
namespace {

constexpr char kOrigin[] = "https://launcher.example.test";
constexpr char kIngest[] = "https://launcher.example.test/api/analytics/events/";
constexpr char kVersion[] = "160.0.8195.45";

struct SentRequest {
  GURL url;
  std::string method;
  std::string context_header;
  std::string cookie_header;
  std::string authorization_header;
  int load_flags = 0;
  std::string body;
};

class AnalyticsServiceTest : public testing::Test {
 protected:
  AnalyticsServiceTest()
      : shared_factory_(
            base::MakeRefCounted<network::WeakWrapperSharedURLLoaderFactory>(
                &factory_)) {
    AnalyticsConsent::RegisterPrefs(prefs_.registry());
    factory_.SetInterceptor(base::BindRepeating(
        &AnalyticsServiceTest::OnRequest, base::Unretained(this)));
    SetStatus(net::HTTP_ACCEPTED);
  }

  void OnRequest(const network::ResourceRequest& request) {
    SentRequest sent;
    sent.url = request.url;
    sent.method = request.method;
    sent.load_flags = request.load_flags;
    sent.context_header =
        request.headers.GetHeader(kContextHeader).value_or("<none>");
    sent.cookie_header = request.headers.GetHeader("Cookie").value_or("");
    sent.authorization_header =
        request.headers.GetHeader("Authorization").value_or("");
    sent.body = network::GetUploadData(request);
    sent_.push_back(std::move(sent));
  }

  void SetStatus(net::HttpStatusCode status) {
    factory_.ClearResponses();
    factory_.AddResponse(kIngest, "{}", status);
  }

  AnalyticsService::Options MakeOptions(Eligibility eligibility = {}) {
    AnalyticsService::Options options;
    options.local_state = &prefs_;
    options.url_loader_factory = shared_factory_;
    options.launcher_origin = GURL(kOrigin);
    options.app_version = kVersion;
    options.os = "linux";
    options.eligibility = std::move(eligibility);
    return options;
  }

  void StartService(Eligibility eligibility = {}) {
    service_ = std::make_unique<AnalyticsService>();
    service_->Start(MakeOptions(std::move(eligibility)));
  }

  void Settle(base::TimeDelta by = base::Minutes(2)) {
    task_environment_.FastForwardBy(by);
  }

  // The events of every request that went out, as `name` or `name:CODE`.
  std::vector<std::string> SentEvents() {
    std::vector<std::string> names;
    for (const SentRequest& sent : sent_) {
      std::optional<base::DictValue> body =
          base::JSONReader::ReadDict(sent.body, base::JSON_PARSE_RFC);
      EXPECT_TRUE(body.has_value()) << sent.body;
      if (!body) {
        continue;
      }
      for (const base::Value& event : *body->FindList("events")) {
        std::string name = *event.GetDict().FindString("event");
        if (const std::string* code =
                event.GetDict().FindDict("properties")->FindString(
                    "error_code")) {
          name += ":" + *code;
        }
        names.push_back(std::move(name));
      }
    }
    return names;
  }

  std::string IdOf(size_t request) {
    std::optional<base::DictValue> body =
        base::JSONReader::ReadDict(sent_.at(request).body, base::JSON_PARSE_RFC);
    return *body->FindString("id");
  }

  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  TestingPrefServiceSimple prefs_;
  network::TestURLLoaderFactory factory_;
  scoped_refptr<network::WeakWrapperSharedURLLoaderFactory> shared_factory_;
  std::vector<SentRequest> sent_;
  std::unique_ptr<AnalyticsService> service_;
};

TEST_F(AnalyticsServiceTest, NothingIsSentBeforeTheAnswerIsYes) {
  StartService();
  EXPECT_TRUE(service_->ShouldAsk());
  EXPECT_FALSE(service_->active());
  Record(Event::kSpaceCreated);
  RecordError(ErrorCode::kSyncFailed);
  Record(Event::kCommandBarUsed);
  EXPECT_EQ(service_->queued_events_for_testing(), 0u);
  Settle(base::Hours(2));
  EXPECT_TRUE(sent_.empty());
  EXPECT_EQ(factory_.NumPending(), 0);
}

TEST_F(AnalyticsServiceTest, ANoSendsNothingEither) {
  StartService();
  EXPECT_TRUE(service_->SetEnabled(false));
  EXPECT_TRUE(service_->answered());
  EXPECT_FALSE(service_->ShouldAsk());
  Record(Event::kTabMovedToCloud);
  Settle(base::Hours(2));
  EXPECT_TRUE(sent_.empty());
}

TEST_F(AnalyticsServiceTest, AYesSendsStartedAndLaterEventsInBatches) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  EXPECT_TRUE(service_->active());
  EXPECT_TRUE(IsValidAnalyticsId(service_->id()));
  Record(Event::kSpaceCreated);
  Record(Event::kCommandBarUsed);
  RecordError(ErrorCode::kUpdateFailed);
  Settle();
  ASSERT_EQ(sent_.size(), 1u);  // one batch
  EXPECT_EQ(SentEvents(),
            (std::vector<std::string>{"app_started", "space_created",
                                      "command_bar_used",
                                      "app_error:UPDATE_FAILED"}));
  const SentRequest& request = sent_[0];
  EXPECT_EQ(request.url.spec(), kIngest);
  EXPECT_EQ(request.method, "POST");
  EXPECT_EQ(request.context_header, "user");
  EXPECT_TRUE(request.cookie_header.empty());
  EXPECT_TRUE(request.authorization_header.empty());
  EXPECT_EQ(IdOf(0), service_->id());
}

TEST_F(AnalyticsServiceTest, ABatchHasAtMostTenEventsAndRequestsAreSpacedOut) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  for (int i = 0; i < 25; ++i) {
    Record(Event::kSpaceCreated);
  }
  Settle(base::Minutes(10));
  // 1 start event + 25 recorded, in groups of ten.
  size_t total = 0;
  for (const SentRequest& sent : sent_) {
    std::optional<base::DictValue> body =
        base::JSONReader::ReadDict(sent.body, base::JSON_PARSE_RFC);
    const size_t count = body->FindList("events")->size();
    EXPECT_LE(count, kMaxEventsPerRequest);
    total += count;
  }
  EXPECT_EQ(total, 26u);
  EXPECT_EQ(sent_.size(), 3u);
}

TEST_F(AnalyticsServiceTest, AFloodNeverExceedsTheQueueOrTheRequestRate) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  for (int i = 0; i < 5000; ++i) {
    Record(Event::kCommandBarUsed);
  }
  EXPECT_LE(service_->queued_events_for_testing(),
            AnalyticsService::kMaxQueuedEvents);
  // In any minute the browser stays well below what the server allows.
  Settle(base::Minutes(1));
  EXPECT_LT(sent_.size(), kServerMaxRequestsPerMinutePerId / 2);
  Settle(base::Minutes(10));
  EXPECT_LE(sent_.size(), 5u);
}

TEST_F(AnalyticsServiceTest, TurningItOffDeletesTheIdAndDropsWhatWaits) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  const std::string id = service_->id();
  ASSERT_FALSE(id.empty());
  Record(Event::kSpaceCreated);
  EXPECT_GT(service_->queued_events_for_testing(), 0u);

  ASSERT_TRUE(service_->SetEnabled(false));
  EXPECT_TRUE(service_->id().empty());
  EXPECT_EQ(prefs_.GetString("cloud_chrome.analytics.id"), "");
  EXPECT_EQ(service_->queued_events_for_testing(), 0u);
  Record(Event::kSpaceCreated);
  RecordError(ErrorCode::kSyncFailed);
  Settle(base::Hours(2));
  EXPECT_TRUE(sent_.empty());
  EXPECT_EQ(factory_.NumPending(), 0);
}

TEST_F(AnalyticsServiceTest, AnOptOutWhileARequestIsInFlightSendsNothingMore) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  // Hold the answer so the request stays in flight.
  factory_.ClearResponses();
  Settle(base::Seconds(25));
  ASSERT_EQ(sent_.size(), 1u);
  Record(Event::kSpaceCreated);
  ASSERT_TRUE(service_->SetEnabled(false));
  factory_.AddResponse(kIngest, "{}", net::HTTP_ACCEPTED);
  Settle(base::Hours(1));
  EXPECT_EQ(sent_.size(), 1u);
  EXPECT_EQ(service_->queued_events_for_testing(), 0u);
}

TEST_F(AnalyticsServiceTest, AYesAfterANoMakesANewIdAndOnlyThenSends) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  const std::string first = service_->id();
  Settle();
  ASSERT_EQ(sent_.size(), 1u);
  EXPECT_EQ(IdOf(0), first);
  ASSERT_TRUE(service_->SetEnabled(false));
  Settle(base::Hours(1));
  EXPECT_EQ(sent_.size(), 1u);

  ASSERT_TRUE(service_->SetEnabled(true));
  EXPECT_NE(service_->id(), first);
  Settle();
  ASSERT_EQ(sent_.size(), 2u);
  EXPECT_EQ(IdOf(1), service_->id());
  EXPECT_NE(IdOf(1), IdOf(0));
}

TEST_F(AnalyticsServiceTest, ASandboxOrTestRunNeverSendsEvenWithAYes) {
  // The answer is yes in the stored state, as a profile copied from a person's
  // browser would have it, but this run is automated.
  {
    AnalyticsConsent consent(&prefs_);
    consent.Enable();
  }
  Eligibility blocked;
  blocked.reason = BlockReason::kAutomationSwitch;
  blocked.detail = "remote-debugging-port";
  StartService(blocked);
  EXPECT_TRUE(service_->enabled());
  EXPECT_FALSE(service_->eligible());
  EXPECT_FALSE(service_->active());
  EXPECT_FALSE(service_->ShouldAsk());
  Record(Event::kSpaceCreated);
  RecordError(ErrorCode::kGpuProcessCrashed);
  EXPECT_EQ(service_->queued_events_for_testing(), 0u);
  Settle(base::Hours(3));
  EXPECT_TRUE(sent_.empty());
  EXPECT_EQ(factory_.NumPending(), 0);
}

TEST_F(AnalyticsServiceTest, ABlockedRunCannotBeSwitchedOn) {
  Eligibility blocked;
  blocked.reason = BlockReason::kTestSwitch;
  StartService(blocked);
  EXPECT_FALSE(service_->SetEnabled(true));
  EXPECT_FALSE(service_->enabled());
  EXPECT_TRUE(service_->id().empty());
  Settle(base::Hours(1));
  EXPECT_TRUE(sent_.empty());
  // Turning it off is always possible.
  EXPECT_TRUE(service_->SetEnabled(false));
}

TEST_F(AnalyticsServiceTest, BecomingBlockedAfterAYesEmptiesTheQueue) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  Record(Event::kSpaceCreated);
  Eligibility blocked;
  blocked.reason = BlockReason::kEnvironment;
  service_->SetEligibilityForTesting(blocked);
  EXPECT_EQ(service_->queued_events_for_testing(), 0u);
  Record(Event::kSpaceCreated);
  Settle(base::Hours(1));
  EXPECT_TRUE(sent_.empty());
}

TEST_F(AnalyticsServiceTest, AnUpdateIsReportedWithThePreviousVersionOnce) {
  {
    AnalyticsConsent consent(&prefs_);
    consent.Enable();
    consent.SetLastVersion("160.0.8195.44");
  }
  StartService();
  Settle();
  ASSERT_EQ(sent_.size(), 1u);
  EXPECT_EQ(SentEvents(),
            (std::vector<std::string>{"app_updated", "app_started"}));
  EXPECT_NE(sent_[0].body.find(R"("previous_version":"160.0.8195.44")"),
            std::string::npos);
  EXPECT_NE(sent_[0].body.find(R"("app_version":"160.0.8195.45")"),
            std::string::npos);
  EXPECT_EQ(prefs_.GetString("cloud_chrome.analytics.last_version"), kVersion);

  // The next start is not an update.
  sent_.clear();
  service_.reset();
  StartService();
  Settle();
  EXPECT_EQ(SentEvents(), (std::vector<std::string>{"app_started"}));
}

TEST_F(AnalyticsServiceTest, AFirstYesIsNotAnUpdate) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  Settle();
  EXPECT_EQ(SentEvents(), (std::vector<std::string>{"app_started"}));
}

TEST_F(AnalyticsServiceTest, TheSameErrorIsReportedOnceInAWhile) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  for (int i = 0; i < 20; ++i) {
    RecordError(ErrorCode::kSyncFailed);
  }
  RecordError(ErrorCode::kRendererCrashed);
  Settle();
  EXPECT_EQ(SentEvents(),
            (std::vector<std::string>{"app_started", "app_error:SYNC_FAILED",
                                      "app_error:RENDERER_CRASHED"}));
  Settle(AnalyticsService::kErrorRepeatInterval);
  RecordError(ErrorCode::kSyncFailed);
  Settle();
  EXPECT_EQ(SentEvents().back(), "app_error:SYNC_FAILED");
  EXPECT_EQ(SentEvents().size(), 4u);
}

TEST_F(AnalyticsServiceTest, ASlowDownAnswerPausesAndAFailureIsNotRepeated) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  SetStatus(net::HTTP_TOO_MANY_REQUESTS);
  Settle(base::Seconds(30));
  ASSERT_EQ(sent_.size(), 1u);
  Record(Event::kSpaceCreated);
  Settle(base::Minutes(4));
  EXPECT_EQ(sent_.size(), 1u);  // paused
  SetStatus(net::HTTP_ACCEPTED);
  Settle(base::Minutes(2));
  ASSERT_EQ(sent_.size(), 2u);
  // The batch that was refused with 429 is gone, not queued again.
  EXPECT_EQ(SentEvents(),
            (std::vector<std::string>{"app_started", "space_created"}));
}

TEST_F(AnalyticsServiceTest, ServerErrorsDropTheBatchAndBackOff) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  SetStatus(net::HTTP_BAD_GATEWAY);
  for (int round = 0; round < 6; ++round) {
    Record(Event::kSpaceCreated);
    Settle(base::Minutes(1));
  }
  // Three failures, then a long pause: not one request a minute for ever.
  EXPECT_LE(sent_.size(), 3u);
  EXPECT_LE(service_->queued_events_for_testing(), 6u);
}

TEST_F(AnalyticsServiceTest, EveryEventAndCodeGoesOutExactlyAsListed) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  std::set<std::string> expected = {"app_started"};
  for (Event event : kAllEvents) {
    if (event == Event::kAppStarted || event == Event::kAppUpdated ||
        event == Event::kAppError) {
      continue;
    }
    Record(event);
    expected.insert(std::string(EventName(event)));
  }
  for (ErrorCode code : kAllErrorCodes) {
    RecordError(code);
    expected.insert("app_error:" + std::string(ErrorCodeName(code)));
    // Each code is separate; a second round would be suppressed.
  }
  Settle(base::Minutes(10));
  std::vector<std::string> sent = SentEvents();
  EXPECT_EQ(std::set<std::string>(sent.begin(), sent.end()), expected);
  for (const SentRequest& request : sent_) {
    std::optional<base::DictValue> body =
        base::JSONReader::ReadDict(request.body, base::JSON_PARSE_RFC);
    ASSERT_TRUE(body.has_value());
    EXPECT_EQ(body->size(), 3u);
    for (const base::Value& event : *body->FindList("events")) {
      const base::DictValue& dict = event.GetDict();
      EXPECT_EQ(dict.size(), 2u);
      const std::optional<Event> parsed =
          EventFromName(*dict.FindString("event"));
      ASSERT_TRUE(parsed.has_value());
      EXPECT_EQ(dict.FindDict("properties")->size(),
                EventProperties(*parsed).size());
    }
  }
}

TEST_F(AnalyticsServiceTest, RecordRefusesEventsThatCarryData) {
  StartService();
  ASSERT_TRUE(service_->SetEnabled(true));
  // The service only takes data-free events through the recorder; started,
  // updated and error events have their own paths.
  service_->RecordEvent(Event::kAppUpdated, std::nullopt);
  service_->RecordEvent(Event::kAppError, std::nullopt);
  service_->RecordEvent(Event::kSpaceCreated, ErrorCode::kUnknown);
  Settle();
  EXPECT_EQ(SentEvents(), (std::vector<std::string>{"app_started"}));
}

TEST_F(AnalyticsServiceTest, WithoutAUsableOriginNothingIsSent) {
  service_ = std::make_unique<AnalyticsService>();
  AnalyticsService::Options options = MakeOptions();
  options.launcher_origin = GURL("https://launcher.example.test/some/path");
  service_->Start(std::move(options));
  ASSERT_TRUE(service_->SetEnabled(true));
  Record(Event::kSpaceCreated);
  Settle(base::Hours(1));
  EXPECT_TRUE(sent_.empty());
  EXPECT_EQ(factory_.NumPending(), 0);
}

TEST_F(AnalyticsServiceTest, ABadVersionDisablesSendingButNotTheAnswer) {
  service_ = std::make_unique<AnalyticsService>();
  AnalyticsService::Options options = MakeOptions();
  options.app_version = "160.0.8195.45-custom";
  service_->Start(std::move(options));
  ASSERT_TRUE(service_->SetEnabled(true));
  EXPECT_FALSE(service_->active());
  Record(Event::kSpaceCreated);
  Settle(base::Hours(1));
  EXPECT_TRUE(sent_.empty());
}

TEST_F(AnalyticsServiceTest, WithoutAServiceTheRecorderDoesNothing) {
  EXPECT_EQ(GetRecorderSink(), nullptr);
  Record(Event::kSpaceCreated);
  RecordError(ErrorCode::kUnknown);
  service_ = std::make_unique<AnalyticsService>();
  EXPECT_EQ(GetRecorderSink(), nullptr);  // not until Start()
  service_->Start(MakeOptions());
  EXPECT_EQ(GetRecorderSink(), service_.get());
  service_.reset();
  EXPECT_EQ(GetRecorderSink(), nullptr);
}

class CountingSink : public RecorderSink {
 public:
  void RecordEvent(Event event, std::optional<ErrorCode> code) override {
    events.push_back(event);
    codes.push_back(code);
  }
  std::vector<Event> events;
  std::vector<std::optional<ErrorCode>> codes;
};

TEST(AnalyticsRecorderTest, RoutesToTheSinkAndKeepsDataEventsOut) {
  CountingSink sink;
  ScopedRecorderSink scoped(&sink);
  Record(Event::kSpaceCreated);
  RecordError(ErrorCode::kSyncFailed);
  ASSERT_EQ(sink.events.size(), 2u);
  EXPECT_EQ(sink.events[0], Event::kSpaceCreated);
  EXPECT_EQ(sink.events[1], Event::kAppError);
  EXPECT_EQ(sink.codes[1], ErrorCode::kSyncFailed);
}

}  // namespace
}  // namespace cloud_chrome::analytics
