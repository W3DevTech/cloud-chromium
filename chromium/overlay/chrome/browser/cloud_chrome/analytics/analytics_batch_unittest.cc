// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_batch.h"

#include <set>
#include <string>
#include <vector>

#include "base/containers/span.h"
#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/strings/strcat.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_allowlist.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::analytics {
namespace {

constexpr char kId[] = "0b9d4f58-3a1c-4e6b-9a52-6f1e7c8d2a30";

TEST(AnalyticsAllowlistTest, EveryEventHasANameAndRoundTrips) {
  std::set<std::string_view> names;
  for (Event event : kAllEvents) {
    const std::string_view name = EventName(event);
    EXPECT_FALSE(name.empty());
    EXPECT_TRUE(names.insert(name).second) << name;
    EXPECT_EQ(EventFromName(name), event);
    // Every event carries the version and the system, in this order.
    base::span<const Property> properties = EventProperties(event);
    ASSERT_GE(properties.size(), 2u) << name;
    EXPECT_EQ(properties[0], Property::kAppVersion);
  }
  EXPECT_EQ(names.size(), kEventCount);
  EXPECT_EQ(kAllEvents.size(), 9u);
}

TEST(AnalyticsAllowlistTest, UnknownNamesAreNotEvents) {
  for (std::string_view name :
       {"", "App_Started", "app_started ", "page_viewed", "$pageview",
        "autocapture", "session_recording", "app_started\n", "../app_started"}) {
    EXPECT_FALSE(EventFromName(name).has_value()) << name;
  }
}

TEST(AnalyticsAllowlistTest, ErrorCodesAreFixedWords) {
  std::set<std::string_view> names;
  for (ErrorCode code : kAllErrorCodes) {
    const std::string_view name = ErrorCodeName(code);
    EXPECT_TRUE(names.insert(name).second);
    EXPECT_EQ(ErrorCodeFromName(name), code);
    for (char c : name) {
      EXPECT_TRUE((c >= 'A' && c <= 'Z') || c == '_') << name;
    }
  }
  EXPECT_FALSE(ErrorCodeFromName("sync_failed").has_value());
  EXPECT_FALSE(ErrorCodeFromName("Connection refused by 10.0.0.1").has_value());
  EXPECT_TRUE(ErrorCodeFromName("UNKNOWN").has_value());
}

TEST(AnalyticsAllowlistTest, TheIngestPathEndsInASlashAndNamesNoHost) {
  const std::string_view path = kIngestPath;
  EXPECT_EQ(path, "/api/analytics/events/");
  EXPECT_EQ(path.back(), '/');
  EXPECT_EQ(std::string_view(kContextHeader), "x-cloudchromium-analytics-context");
}

TEST(AnalyticsBatchTest, VersionsAreFourPlainNumbers) {
  for (std::string_view good :
       {"160.0.8195.45", "0.0.0.0", "1.2.3.4", "999.999.99999.999",
        "160.0.8195.0", "10.20.30.40"}) {
    EXPECT_TRUE(IsValidVersion(good)) << good;
  }
  for (std::string_view bad :
       {"", "160", "160.0", "160.0.8195", "160.0.8195.45.1", "160.0.8195.",
        ".160.0.8195.45", "160..8195.45", "160.0.8195.45 ", " 160.0.8195.45",
        "160.0.8195.45\n", "01.0.0.0", "160.00.8195.45", "160.0.08195.45",
        "160.0.8195.045", "1000.0.0.0", "1.1000.0.0", "1.1.100000.0",
        "1.1.1.1000", "a.b.c.d", "160.0.8195.45-beta", "160.0.8195.45+x",
        "1.0-johnsmithgmail", "1.0+my.bank.com", "160.0.8195.45a",
        "-1.0.0.0", "1e2.0.0.0", "160.0.8195.4\xd9\xa5",
        "123456789012345678901234567890123456"}) {
    EXPECT_FALSE(IsValidVersion(bad)) << bad;
  }
}

TEST(AnalyticsBatchTest, TheIdIsALowercaseVersion4Uuid) {
  EXPECT_TRUE(IsValidAnalyticsId(kId));
  for (std::string_view bad :
       {"", "0b9d4f58-3a1c-4e6b-9a52-6f1e7c8d2a3",
        "0b9d4f58-3a1c-4e6b-9a52-6f1e7c8d2a300",
        "0B9D4F58-3A1C-4E6B-9A52-6F1E7C8D2A30",   // upper case
        "0b9d4f58-3a1c-3e6b-9a52-6f1e7c8d2a30",   // version 3
        "0b9d4f58-3a1c-4e6b-ca52-6f1e7c8d2a30",   // variant c
        "0b9d4f583a1c4e6b9a526f1e7c8d2a30",        // no dashes
        "0b9d4f58-3a1c-4e6b-9a52-6f1e7c8d2a3g",
        "install-0b9d4f58-3a1c-4e6b-9a52-6f1e",
        "a@b.example"}) {
    EXPECT_FALSE(IsValidAnalyticsId(bad)) << bad;
  }
}

TEST(AnalyticsBatchTest, OsIsOneOfTheListedFamilies) {
  for (std::string_view os : {"linux", "mac", "windows", "other"}) {
    EXPECT_TRUE(IsValidOs(os)) << os;
  }
  for (std::string_view os : {"", "Linux", "ubuntu", "darwin", "linux "}) {
    EXPECT_FALSE(IsValidOs(os)) << os;
  }
  EXPECT_TRUE(IsValidOs(CurrentOs()));
}

EventRecord RecordFor(Event event) {
  EventRecord record;
  record.event = event;
  if (event == Event::kAppError) {
    record.error_code = ErrorCode::kSyncFailed;
  }
  if (event == Event::kAppUpdated) {
    record.previous_version = "160.0.8195.44";
  }
  return record;
}

base::DictValue ParseBody(const std::string& body) {
  std::optional<base::DictValue> parsed =
      base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC);
  EXPECT_TRUE(parsed.has_value()) << body;
  return parsed ? std::move(*parsed) : base::DictValue();
}

TEST(AnalyticsBatchTest, EveryEventBuildsExactlyItsListedProperties) {
  for (Event event : kAllEvents) {
    const EventRecord record = RecordFor(event);
    std::optional<std::string> body =
        BuildRequestBody(kId, "160.0.8195.45", "linux", base::span_from_ref(record));
    ASSERT_TRUE(body.has_value()) << EventName(event);
    base::DictValue parsed = ParseBody(*body);
    // The top level is exactly id, context and events.
    EXPECT_EQ(parsed.size(), 3u);
    EXPECT_EQ(*parsed.FindString("id"), kId);
    EXPECT_EQ(*parsed.FindString("context"), "user");
    const base::ListValue* events = parsed.FindList("events");
    ASSERT_TRUE(events);
    ASSERT_EQ(events->size(), 1u);
    const base::DictValue& sent = (*events)[0].GetDict();
    EXPECT_EQ(sent.size(), 2u);
    EXPECT_EQ(*sent.FindString("event"), EventName(event));
    const base::DictValue* properties = sent.FindDict("properties");
    ASSERT_TRUE(properties);
    base::span<const Property> listed = EventProperties(event);
    EXPECT_EQ(properties->size(), listed.size()) << EventName(event);
    for (Property property : listed) {
      const std::string* value = properties->FindString(PropertyName(property));
      ASSERT_TRUE(value) << EventName(event) << " " << PropertyName(property);
      switch (property) {
        case Property::kAppVersion:
          EXPECT_EQ(*value, "160.0.8195.45");
          break;
        case Property::kPreviousVersion:
          EXPECT_EQ(*value, "160.0.8195.44");
          break;
        case Property::kOs:
          EXPECT_EQ(*value, "linux");
          break;
        case Property::kErrorCode:
          EXPECT_EQ(*value, "SYNC_FAILED");
          break;
      }
    }
  }
}

TEST(AnalyticsBatchTest, EveryErrorCodeBuilds) {
  for (ErrorCode code : kAllErrorCodes) {
    EventRecord record;
    record.event = Event::kAppError;
    record.error_code = code;
    std::optional<std::string> body =
        BuildRequestBody(kId, "160.0.8195.45", "mac", base::span_from_ref(record));
    ASSERT_TRUE(body.has_value()) << ErrorCodeName(code);
    EXPECT_NE(body->find(std::string("\"") + std::string(ErrorCodeName(code)) +
                         "\""),
              std::string::npos);
  }
}

TEST(AnalyticsBatchTest, AFullBatchBuildsAndOneMoreDoesNot) {
  std::vector<EventRecord> records;
  for (size_t i = 0; i < kMaxEventsPerRequest; ++i) {
    records.push_back(RecordFor(kAllEvents[i % kEventCount]));
  }
  std::optional<std::string> body =
      BuildRequestBody(kId, "160.0.8195.45", "windows", records);
  ASSERT_TRUE(body.has_value());
  EXPECT_LT(body->size(), kMaxBodyBytes);
  records.push_back(RecordFor(Event::kAppStarted));
  EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45", "windows", records));
  EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45", "windows", {}));
}

TEST(AnalyticsBatchTest, AnythingThatDoesNotMatchTheAllowlistIsRefused) {
  const EventRecord started = RecordFor(Event::kAppStarted);
  const EventRecord error = RecordFor(Event::kAppError);
  const EventRecord updated = RecordFor(Event::kAppUpdated);
  EXPECT_TRUE(BuildRequestBody(kId, "160.0.8195.45", "linux", base::span_from_ref(started)));

  // The id, version and os that go on every event.
  EXPECT_FALSE(BuildRequestBody("", "160.0.8195.45", "linux", base::span_from_ref(started)));
  EXPECT_FALSE(BuildRequestBody("system-id-123", "160.0.8195.45", "linux",
                                base::span_from_ref(started)));
  EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45-x", "linux", base::span_from_ref(started)));
  EXPECT_FALSE(BuildRequestBody(kId, "", "linux", base::span_from_ref(started)));
  EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45", "Linux", base::span_from_ref(started)));
  EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45", "alice-laptop",
                                base::span_from_ref(started)));

  // An error code only on app_error, and always there.
  EventRecord started_with_code = started;
  started_with_code.error_code = ErrorCode::kUnknown;
  EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45", "linux",
                                base::span_from_ref(started_with_code)));
  EventRecord error_without_code = error;
  error_without_code.error_code.reset();
  EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45", "linux",
                                base::span_from_ref(error_without_code)));

  // A previous version only on app_updated, and always a valid one there.
  EventRecord started_with_previous = started;
  started_with_previous.previous_version = "160.0.8195.44";
  EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45", "linux",
                                base::span_from_ref(started_with_previous)));
  EventRecord updated_without = updated;
  updated_without.previous_version.clear();
  EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45", "linux",
                                base::span_from_ref(updated_without)));
  for (const char* bad : {"alice@example.com", "160.0.8195.45-dev",
                          "https://mail.example/inbox", "160.0"}) {
    EventRecord updated_bad = updated;
    updated_bad.previous_version = bad;
    EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45", "linux",
                                  base::span_from_ref(updated_bad)))
        << bad;
  }

  // One bad record spoils the whole batch.
  const EventRecord mixed[] = {started, error_without_code, started};
  EXPECT_FALSE(BuildRequestBody(kId, "160.0.8195.45", "linux", mixed));
}

TEST(AnalyticsBatchTest, OnlyTheLaunchersIngestPathIsADestination) {
  for (const char* good :
       {"https://cloudchromium.w3dev.app/api/analytics/events/",
        "https://example.test:8443/api/analytics/events/",
        "http://127.0.0.1:4100/api/analytics/events/",
        "http://localhost:4100/api/analytics/events/"}) {
    EXPECT_TRUE(IsAllowedIngestUrl(GURL(good))) << good;
  }
  for (const char* bad :
       {"", "not a url", "https://cloudchromium.w3dev.app/api/analytics/events",
        "https://cloudchromium.w3dev.app/api/analytics/events//",
        "https://cloudchromium.w3dev.app/api/analytics/events/?x=1",
        "https://cloudchromium.w3dev.app/api/analytics/events/#x",
        "https://user:pw@cloudchromium.w3dev.app/api/analytics/events/",
        "https://cloudchromium.w3dev.app/api/installs/",
        "https://cloudchromium.w3dev.app/",
        "http://cloudchromium.w3dev.app/api/analytics/events/",
        "http://10.0.0.1/api/analytics/events/",
        "http://127.0.0.1.evil.test/api/analytics/events/",
        "ftp://cloudchromium.w3dev.app/api/analytics/events/",
        "data:text/plain,x", "javascript:alert(1)",
        "https://us.i.posthog.com/batch/", "https://us.i.posthog.com/capture/"}) {
    EXPECT_FALSE(IsAllowedIngestUrl(GURL(bad))) << bad;
  }
}

TEST(AnalyticsBatchTest, TheIngestUrlIsBuiltFromABareOriginOnly) {
  EXPECT_EQ(IngestUrlForOrigin(GURL("https://cloudchromium.w3dev.app")).spec(),
            "https://cloudchromium.w3dev.app/api/analytics/events/");
  EXPECT_EQ(IngestUrlForOrigin(GURL("https://cloudchromium.w3dev.app/")).spec(),
            "https://cloudchromium.w3dev.app/api/analytics/events/");
  EXPECT_EQ(IngestUrlForOrigin(GURL("http://127.0.0.1:4100")).spec(),
            "http://127.0.0.1:4100/api/analytics/events/");
  for (const char* bad :
       {"", "http://cloudchromium.w3dev.app", "https://h.test/path",
        "https://h.test/?q=1", "https://u:p@h.test", "ftp://h.test"}) {
    EXPECT_TRUE(IngestUrlForOrigin(GURL(bad)).is_empty()) << bad;
  }
}

// When CLOUDCHROMIUM_ANALYTICS_DUMP_DIR is set, writes the request body of every
// event (and every error code) there, one file each. A test on the server side
// (packages/launcher/test/analytics-browser-allowlist.test.ts) feeds them to
// the launcher's own validator, so the two sides are checked against each
// other, not only against the same list.
TEST(AnalyticsBatchTest, DumpsBodiesForTheServerSideCheck) {
  std::optional<std::string> dump = base::Environment::Create()->GetVar(
      "CLOUDCHROMIUM_ANALYTICS_DUMP_DIR");
  if (!dump || dump->empty()) {
    GTEST_SKIP() << "CLOUDCHROMIUM_ANALYTICS_DUMP_DIR is not set";
  }
  const std::string dump_dir = *dump;
  const base::FilePath dir = base::FilePath::FromUTF8Unsafe(dump_dir);
  auto write = [&](const std::string& name, const EventRecord& record) {
    std::optional<std::string> body =
        BuildRequestBody(kId, "160.0.8195.45", "linux", base::span_from_ref(record));
    ASSERT_TRUE(body.has_value());
    ASSERT_TRUE(base::WriteFile(dir.AppendASCII(name + ".json"), *body));
  };
  for (Event event : kAllEvents) {
    if (event != Event::kAppError) {
      write(std::string(EventName(event)), RecordFor(event));
    }
  }
  for (ErrorCode code : kAllErrorCodes) {
    EventRecord record;
    record.event = Event::kAppError;
    record.error_code = code;
    write("app_error_" + std::string(ErrorCodeName(code)), record);
  }
  for (std::string_view os : kOsValues) {
    const EventRecord record = RecordFor(Event::kAppStarted);
    std::optional<std::string> body =
        BuildRequestBody(kId, "160.0.8195.45", os, base::span_from_ref(record));
    ASSERT_TRUE(body.has_value());
    ASSERT_TRUE(base::WriteFile(
        dir.AppendASCII("app_started_os_" + std::string(os) + ".json"), *body));
  }
}

}  // namespace
}  // namespace cloud_chrome::analytics
