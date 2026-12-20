// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_model.h"

#include <string>
#include <vector>

#include "base/json/json_reader.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/time/time.h"
#include "base/values.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace cloud_chrome::tab_sync {
namespace {

constexpr char kInstall[] = "0b6f7c1e-8f3a-4a7e-9a52-3c1d2b4e5f60";

LocalTab Tab(const std::string& url, const std::string& title = "T",
             bool active = false) {
  return LocalTab{.title = title, .url = GURL(url), .active = active};
}

LocalSpace Space(const std::string& id, std::vector<LocalTab> tabs,
                 const std::string& name = "Work") {
  return LocalSpace{.space_id = id, .name = name, .tabs = std::move(tabs)};
}

std::vector<SyncedSpace> Build(const std::vector<LocalSpace>& spaces) {
  return BuildSyncedSpaces(spaces, kInstall, "Laptop");
}

TEST(CloudTabSyncModelTest, OnlyWebPagesSync) {
  EXPECT_TRUE(IsSyncableTabUrl(GURL("https://example.com/a?b=1")));
  EXPECT_TRUE(IsSyncableTabUrl(GURL("http://example.com/")));
  EXPECT_FALSE(IsSyncableTabUrl(GURL("chrome://settings/")));
  EXPECT_FALSE(IsSyncableTabUrl(GURL("file:///etc/hosts")));
  EXPECT_FALSE(IsSyncableTabUrl(GURL("devtools://devtools/bundled/x.html")));
  EXPECT_FALSE(IsSyncableTabUrl(GURL("about:blank")));
  EXPECT_FALSE(IsSyncableTabUrl(GURL("data:text/html,hi")));
  EXPECT_FALSE(IsSyncableTabUrl(GURL("view-source:https://example.com/")));
  EXPECT_FALSE(IsSyncableTabUrl(GURL("chrome-extension://abc/page.html")));
  EXPECT_FALSE(IsSyncableTabUrl(GURL("https://user:secret@example.com/")));
  EXPECT_FALSE(IsSyncableTabUrl(GURL("not a url")));
  EXPECT_FALSE(IsSyncableTabUrl(GURL()));
}

TEST(CloudTabSyncModelTest, FragmentsAreStripped) {
  EXPECT_EQ("https://example.com/a?b=1",
            SyncUrl(GURL("https://example.com/a?b=1#section")));
  EXPECT_EQ("https://example.com/", SyncUrl(GURL("https://example.com/#")));
  EXPECT_FALSE(SyncUrl(GURL("chrome://settings/#x")).has_value());
}

TEST(CloudTabSyncModelTest, FiltersTabsAndKeepsOrderAndActive) {
  const auto spaces = Build({Space("s1", {
      Tab("https://a.example/#top", "A", true),
      Tab("chrome://newtab/"),
      Tab("file:///tmp/x"),
      Tab("devtools://devtools/x"),
      Tab("https://b.example/", "B")})});
  ASSERT_EQ(1u, spaces.size());
  EXPECT_EQ("s1", spaces[0].space_id);
  EXPECT_EQ("Work", spaces[0].name);
  ASSERT_EQ(2u, spaces[0].tabs.size());
  EXPECT_EQ((SyncedTab{"A", "https://a.example/", true}), spaces[0].tabs[0]);
  EXPECT_EQ((SyncedTab{"B", "https://b.example/", false}), spaces[0].tabs[1]);
}

TEST(CloudTabSyncModelTest, ASpaceWithNoSyncableTabIsStillListed) {
  const auto spaces = Build({Space("s1", {Tab("chrome://newtab/")})});
  ASSERT_EQ(1u, spaces.size());
  EXPECT_TRUE(spaces[0].tabs.empty());
}

TEST(CloudTabSyncModelTest, LimitsSpacesAndTabsPerSpace) {
  std::vector<LocalTab> many;
  for (size_t i = 0; i < kMaxTabsPerSpace + 25; ++i) {
    many.push_back(Tab("https://e.example/" + base::NumberToString(i)));
  }
  std::vector<LocalSpace> locals;
  for (size_t i = 0; i < kMaxSpaces + 5; ++i) {
    locals.push_back(Space("s" + base::NumberToString(i), i == 0 ? many
                                                                 : std::vector<LocalTab>{}));
  }
  const auto spaces = Build(locals);
  ASSERT_EQ(kMaxSpaces, spaces.size());
  EXPECT_EQ(kMaxTabsPerSpace, spaces[0].tabs.size());
  EXPECT_EQ("https://e.example/0", spaces[0].tabs[0].url);
}

TEST(CloudTabSyncModelTest, TitlesAndNamesAreCutOnACharacterBoundary) {
  // Each character is 3 bytes in UTF-8.
  std::string long_title;
  for (int i = 0; i < 1000; ++i) {
    long_title += "\xE2\x82\xAC";
  }
  const auto spaces =
      Build({Space("s1", {Tab("https://a.example/", long_title)}, long_title)});
  ASSERT_EQ(1u, spaces.size());
  EXPECT_LE(spaces[0].tabs[0].title.size(), kMaxTitleBytes);
  EXPECT_LE(spaces[0].name.size(), kMaxNameBytes);
  EXPECT_EQ(0u, spaces[0].tabs[0].title.size() % 3);
}

TEST(CloudTabSyncModelTest, OverlongAddressesAreDropped) {
  const std::string long_url =
      "https://a.example/" + std::string(kMaxUrlBytes, 'x');
  const auto spaces = Build({Space("s1", {Tab(long_url),
                                          Tab("https://b.example/")})});
  ASSERT_EQ(1u, spaces[0].tabs.size());
  EXPECT_EQ("https://b.example/", spaces[0].tabs[0].url);
}

TEST(CloudTabSyncModelTest, PayloadStaysUnderTheServerLimit) {
  // 64 Spaces of 200 tabs with long addresses is far over 256 KB.
  std::vector<LocalSpace> locals;
  for (size_t s = 0; s < kMaxSpaces; ++s) {
    std::vector<LocalTab> tabs;
    for (size_t t = 0; t < kMaxTabsPerSpace; ++t) {
      tabs.push_back(Tab("https://e.example/" + std::string(150, 'p') +
                             base::NumberToString(s * 1000 + t),
                         std::string(80, 'T')));
    }
    locals.push_back(Space("space-" + base::NumberToString(s), std::move(tabs)));
  }
  const auto spaces = Build(locals);
  EXPECT_EQ(kMaxSpaces, spaces.size());
  const std::string body = BuildSpacesUploadBody(kInstall, "Laptop", spaces);
  EXPECT_LE(body.size(), kMaxPayloadBytes);
  // It trims, it does not discard everything.
  size_t kept = 0;
  for (const SyncedSpace& space : spaces) {
    kept += space.tabs.size();
  }
  EXPECT_GT(kept, 500u);
}

TEST(CloudTabSyncModelTest, UploadBodyHasTheServerShape) {
  const auto spaces =
      Build({Space("s1", {Tab("https://a.example/", "A", true)})});
  const auto body = base::JSONReader::ReadDict(
      BuildSpacesUploadBody(kInstall, "  Laptop  ", spaces),
      base::JSON_PARSE_RFC);
  ASSERT_TRUE(body);
  EXPECT_EQ(kInstall, *body->FindString("installId"));
  EXPECT_EQ("Laptop", *body->FindString("deviceName"));
  const base::ListValue* list = body->FindList("spaces");
  ASSERT_TRUE(list);
  ASSERT_EQ(1u, list->size());
  const base::DictValue& space = (*list)[0].GetDict();
  EXPECT_EQ("s1", *space.FindString("spaceId"));
  EXPECT_EQ("Work", *space.FindString("name"));
  const base::DictValue& tab = (*space.FindList("tabs"))[0].GetDict();
  EXPECT_EQ("A", *tab.FindString("title"));
  EXPECT_EQ("https://a.example/", *tab.FindString("url"));
  EXPECT_EQ(true, *tab.FindBool("active"));
}

TEST(CloudTabSyncModelTest, DeviceNameDefaultsAndIsCut) {
  EXPECT_EQ("This device", CleanDeviceName("   "));
  EXPECT_EQ(kMaxDeviceNameBytes,
            CleanDeviceName(std::string(500, 'n')).size());
}

TEST(CloudTabSyncModelTest, FingerprintChangesOnlyWithContent) {
  auto a = Build({Space("s1", {Tab("https://a.example/#one", "A")})});
  auto same = Build({Space("s1", {Tab("https://a.example/#two", "A")})});
  // Fragments are not content: moving within a page uploads nothing.
  EXPECT_EQ(SpacesFingerprint(a), SpacesFingerprint(same));

  EXPECT_NE(SpacesFingerprint(a),
            SpacesFingerprint(Build({Space("s1", {Tab("https://a.example/", "B")})})));
  EXPECT_NE(SpacesFingerprint(a),
            SpacesFingerprint(Build({Space("s1", {Tab("https://a.example/", "A", true)})})));
  EXPECT_NE(SpacesFingerprint(a),
            SpacesFingerprint(Build({Space("s1", {Tab("https://a.example/", "A")}, "Home")})));
  EXPECT_NE(SpacesFingerprint(a),
            SpacesFingerprint(Build({Space("s1", {Tab("https://a.example/", "A"),
                                                  Tab("https://c.example/")})})));
  // A tab that is filtered out changes nothing.
  EXPECT_EQ(SpacesFingerprint(a),
            SpacesFingerprint(Build({Space("s1", {Tab("https://a.example/", "A"),
                                                  Tab("chrome://newtab/")})})));
}

TEST(CloudTabSyncModelTest, TrackerUploadsOnlyOnChangeAndNotMoreOftenThanTheInterval) {
  UploadChangeTracker tracker(base::Seconds(30));
  const base::TimeTicks t0 = base::TimeTicks() + base::Seconds(1000);

  // The first look always uploads.
  EXPECT_TRUE(tracker.ShouldUpload("a", t0));
  tracker.OnAttempt(t0);
  tracker.OnUploaded("a");

  // Unchanged: never, however long it has been.
  EXPECT_FALSE(tracker.ShouldUpload("a", t0 + base::Seconds(31)));
  EXPECT_FALSE(tracker.ShouldUpload("a", t0 + base::Hours(5)));
  EXPECT_FALSE(tracker.ChangedButThrottled("a", t0 + base::Seconds(5)));

  // Changed inside the interval: held back, then allowed.
  EXPECT_FALSE(tracker.ShouldUpload("b", t0 + base::Seconds(29)));
  EXPECT_TRUE(tracker.ChangedButThrottled("b", t0 + base::Seconds(29)));
  EXPECT_TRUE(tracker.ShouldUpload("b", t0 + base::Seconds(30)));
  EXPECT_FALSE(tracker.ChangedButThrottled("b", t0 + base::Seconds(30)));
}

TEST(CloudTabSyncModelTest, TrackerRetriesAFailedUploadAfterTheInterval) {
  UploadChangeTracker tracker(base::Seconds(30));
  const base::TimeTicks t0 = base::TimeTicks() + base::Seconds(1000);
  EXPECT_TRUE(tracker.ShouldUpload("a", t0));
  tracker.OnAttempt(t0);  // Failed: OnUploaded is never called.
  EXPECT_FALSE(tracker.ShouldUpload("a", t0 + base::Seconds(10)));
  EXPECT_TRUE(tracker.ShouldUpload("a", t0 + base::Seconds(30)));
}

TEST(CloudTabSyncModelTest, TrackerResetUploadsAgain) {
  UploadChangeTracker tracker(base::Seconds(30));
  const base::TimeTicks t0 = base::TimeTicks() + base::Seconds(1000);
  tracker.OnAttempt(t0);
  tracker.OnUploaded("a");
  EXPECT_FALSE(tracker.ShouldUpload("a", t0 + base::Minutes(10)));
  tracker.Reset();
  EXPECT_TRUE(tracker.ShouldUpload("a", t0 + base::Seconds(1)));
}

TEST(CloudTabSyncModelTest, ParsesTheDevicesResponse) {
  const char kBody[] = R"({"devices":[
    {"installId":"i2","deviceName":"Desktop","updatedAt":"2026-12-18T10:00:00.000Z",
     "spaces":[{"spaceId":"s1","name":"Work","tabs":[
        {"title":"A","url":"https://a.example/#x","active":true},
        {"title":"Bad","url":"chrome://settings/","active":false},
        {"title":"Creds","url":"https://u:p@a.example/","active":false},
        {"title":"B","url":"https://b.example/","active":false}]},
       "not a space", {"spaceId":"","name":"x","tabs":[]}]},
    "not a device",
    {"installId":"","deviceName":"x","spaces":[]}]})";
  const auto devices = ParseDevicesResponse(kBody);
  ASSERT_TRUE(devices);
  ASSERT_EQ(1u, devices->size());
  const DeviceSnapshot& device = (*devices)[0];
  EXPECT_EQ("i2", device.install_id);
  EXPECT_EQ("Desktop", device.device_name);
  EXPECT_FALSE(device.updated_at.is_null());
  ASSERT_EQ(1u, device.spaces.size());
  EXPECT_EQ("Work", device.spaces[0].name);
  ASSERT_EQ(2u, device.spaces[0].tabs.size());
  EXPECT_EQ((SyncedTab{"A", "https://a.example/", true}),
            device.spaces[0].tabs[0]);
  EXPECT_EQ("https://b.example/", device.spaces[0].tabs[1].url);
}

TEST(CloudTabSyncModelTest, RejectsAMalformedDevicesResponse) {
  EXPECT_FALSE(ParseDevicesResponse("not json"));
  EXPECT_FALSE(ParseDevicesResponse("[]"));
  EXPECT_FALSE(ParseDevicesResponse("{}"));
  EXPECT_FALSE(ParseDevicesResponse(R"({"devices":"x"})"));
  const auto empty = ParseDevicesResponse(R"({"devices":[]})");
  ASSERT_TRUE(empty);
  EXPECT_TRUE(empty->empty());
}

TEST(CloudTabSyncModelTest, ProfilesAreCleaned) {
  const std::string good = NewProfileSyncId();
  EXPECT_TRUE(IsValidProfileSyncId(good));
  EXPECT_FALSE(IsValidProfileSyncId("not-a-uuid"));
  EXPECT_FALSE(IsValidProfileSyncId(""));
  // Uppercase is not the stored form.
  EXPECT_FALSE(IsValidProfileSyncId("0B6F7C1E-8F3A-4A7E-9A52-3C1D2B4E5F60"));
  EXPECT_NE(good, NewProfileSyncId());

  std::vector<SyncedProfile> input = {
      {good, "  ", -4, false},
      {good, "duplicate", 1, false},
      {"bad", "x", 1, false},
      {NewProfileSyncId(), std::string(500, 'n'), 5000, true},
  };
  const auto cleaned = CleanProfiles(input);
  ASSERT_EQ(2u, cleaned.size());
  EXPECT_EQ("Profile", cleaned[0].name);
  EXPECT_EQ(0, cleaned[0].avatar_index);
  EXPECT_EQ(kMaxNameBytes, cleaned[1].name.size());
  EXPECT_EQ(kMaxAvatarIndex, cleaned[1].avatar_index);
  EXPECT_TRUE(cleaned[1].deleted);
}

TEST(CloudTabSyncModelTest, ProfilesRoundTripTheServerShape) {
  const std::string id = NewProfileSyncId();
  const std::vector<SyncedProfile> profiles = {{id, "Work", 3, false}};
  const auto body = base::JSONReader::ReadDict(
      BuildProfilesUploadBody(profiles), base::JSON_PARSE_RFC);
  ASSERT_TRUE(body);
  const base::DictValue& entry = (*body->FindList("profiles"))[0].GetDict();
  EXPECT_EQ(id, *entry.FindString("profileSyncId"));
  EXPECT_EQ("Work", *entry.FindString("name"));
  EXPECT_EQ(3, *entry.FindInt("avatarIndex"));
  EXPECT_EQ(false, *entry.FindBool("deleted"));
  EXPECT_EQ(false, *entry.FindBool("hidden"));

  EXPECT_NE(ProfilesFingerprint(profiles),
            ProfilesFingerprint({{id, "Work", 4, false}}));
  EXPECT_NE(ProfilesFingerprint(profiles),
            ProfilesFingerprint({{id, "Work", 3, true}}));
  // Hidden is not deleted: both are published and told apart.
  EXPECT_NE(ProfilesFingerprint(profiles),
            ProfilesFingerprint({{id, "Work", 3, false, true}}));
  EXPECT_NE(ProfilesFingerprint({{id, "Work", 3, true, false}}),
            ProfilesFingerprint({{id, "Work", 3, false, true}}));
  const auto hidden_body = base::JSONReader::ReadDict(
      BuildProfilesUploadBody({{id, "Work", 3, false, true}}),
      base::JSON_PARSE_RFC);
  ASSERT_TRUE(hidden_body);
  const base::DictValue& hidden_entry =
      (*hidden_body->FindList("profiles"))[0].GetDict();
  EXPECT_EQ(false, *hidden_entry.FindBool("deleted"));
  EXPECT_EQ(true, *hidden_entry.FindBool("hidden"));

  const auto parsed = ParseProfilesResponse(
      R"({"profiles":[{"profileSyncId":")" + id +
      R"(","name":"Work","avatarIndex":3,"updatedAtMs":5,"deleted":true},
        {"profileSyncId":"bad","name":"x","avatarIndex":1,"deleted":false}]})");
  ASSERT_TRUE(parsed);
  ASSERT_EQ(1u, parsed->size());
  EXPECT_EQ((SyncedProfile{id, "Work", 3, true, false}), (*parsed)[0]);
  const auto hidden_parsed = ParseProfilesResponse(
      R"({"profiles":[{"profileSyncId":")" + id +
      R"(","name":"Work","avatarIndex":3,"deleted":false,"hidden":true}]})");
  ASSERT_TRUE(hidden_parsed);
  EXPECT_EQ((SyncedProfile{id, "Work", 3, false, true}), (*hidden_parsed)[0]);
  EXPECT_FALSE(ParseProfilesResponse("{}"));

  // An avatar index outside Chromium's icon range never reaches a profile.
  const auto wild = ParseProfilesResponse(
      R"({"profiles":[{"profileSyncId":")" + id +
      R"(","name":"W","avatarIndex":1000,"deleted":false}]})");
  ASSERT_TRUE(wild);
  ASSERT_EQ(1u, wild->size());
  EXPECT_EQ(kMaxAvatarIndex, (*wild)[0].avatar_index);
}

TEST(CloudTabSyncModelTest, DeletingAProfileHasItsOwnPathAndAnswers) {
  const std::string id = NewProfileSyncId();
  // The trailing slash is needed: requests do not follow redirects.
  EXPECT_EQ("/api/sync/profiles/" + id + "/", BuildProfileDeletePath(id));
  // Anything that is not a profile ID builds no path, so no request is made
  // for it (and a name cannot add path segments).
  EXPECT_EQ("", BuildProfileDeletePath(""));
  EXPECT_EQ("", BuildProfileDeletePath("bad"));
  EXPECT_EQ("", BuildProfileDeletePath(id + "/../spaces"));
  EXPECT_EQ("", BuildProfileDeletePath("../" + id));
  EXPECT_EQ("", BuildProfileDeletePath(base::ToUpperASCII(id)));

  // The data is gone on 200 and when the account holds no such profile (404).
  EXPECT_TRUE(IsProfileDeleteSuccess(200));
  EXPECT_TRUE(IsProfileDeleteSuccess(404));
  for (int status : {-1, 0, 201, 204, 301, 400, 401, 403, 409, 429, 500, 503}) {
    EXPECT_FALSE(IsProfileDeleteSuccess(status)) << status;
  }
}

TEST(CloudTabSyncModelTest, OnlyTombstonesCountAsDeletedOnTheAccount) {
  const std::string gone = NewProfileSyncId();
  const std::string hidden = NewProfileSyncId();
  const std::string live = NewProfileSyncId();
  EXPECT_TRUE(DeletedProfileIds({}).empty());
  const std::vector<std::string> deleted = DeletedProfileIds({
      {live, "Work", 1, false, false},
      {gone, "Deleted profile", 0, true, false},
      // Hidden is not deleted: that profile keeps syncing.
      {hidden, "Home", 2, false, true},
      {"not-an-id", "x", 0, true, false},
  });
  EXPECT_EQ(std::vector<std::string>{gone}, deleted);
}

}  // namespace
}  // namespace cloud_chrome::tab_sync
