// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_history.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::cloud_tabs {
namespace {

using Change = CloudTabHistory::Change;

CloudEntry Entry(int id, const char* path, const char16_t* title = u"t") {
  return {id, GURL(std::string("https://example.com/") + path), title};
}

TEST(CloudTabHistoryTest, FollowsNewEntriesRedirectsAndTitles) {
  CloudTabHistory history;
  EXPECT_EQ(1, history.Push(Entry(10, "a")));
  EXPECT_EQ(Change::kNone, history.Apply({Entry(10, "a")}, 0).change);
  EXPECT_EQ(Change::kUpdate, history.Apply({Entry(10, "a", u"A")}, 0).change);
  // A new entry after ours.
  auto pushed = history.Apply({Entry(10, "a", u"A"), Entry(11, "b")}, 1);
  EXPECT_EQ(Change::kPush, pushed.change);
  EXPECT_EQ(2, pushed.number);
  // location.replace: the old entry is gone, so the tab keeps its place.
  auto replaced = history.Apply({Entry(10, "a", u"A"), Entry(12, "c")}, 1);
  EXPECT_EQ(Change::kUpdate, replaced.change);
  EXPECT_EQ(2, replaced.number);
}

TEST(CloudTabHistoryTest, FollowsThePageGoingBackAndDropsEntriesAhead) {
  CloudTabHistory history;
  history.Push(Entry(10, "a"));
  history.Apply({Entry(10, "a"), Entry(11, "b")}, 1);
  auto back = history.Apply({Entry(10, "a"), Entry(11, "b")}, 0);
  EXPECT_EQ(Change::kGoTo, back.change);
  EXPECT_EQ(1, back.number);
  history.SetCurrent(back.number);
  auto pushed = history.Apply({Entry(10, "a"), Entry(13, "d")}, 1);
  EXPECT_EQ(Change::kPush, pushed.change);
  EXPECT_EQ(3, pushed.number);
  EXPECT_FALSE(history.Get(2));
}

TEST(CloudTabHistoryTest, IgnoresAddressesThatAreNotWebsites) {
  CloudTabHistory history;
  history.Push(Entry(10, "a"));
  EXPECT_EQ(Change::kNone,
            history.Apply({{11, GURL("chrome://settings"), u""}}, 0).change);
  EXPECT_EQ(
      Change::kNone,
      history.Apply({{11, GURL("https://me:pw@example.com/"), u""}}, 0).change);
  EXPECT_EQ(Change::kNone, history.Apply({}, 0).change);
}

TEST(CloudTabHistoryTest, ShowsOnlyWebsitesWithoutCredentials) {
  EXPECT_TRUE(CloudTabHistory::CanShow(GURL("https://example.com/")));
  for (const char* url :
       {"", "about:blank", "data:", "blob:https://example.com/1",
        "chrome-error://chromewebdata/",
        "https://bank.example@evil.example/"}) {
    EXPECT_FALSE(CloudTabHistory::CanShow(GURL(url))) << url;
  }
}

TEST(CloudTabHistoryTest, AnUnboundEntryTakesWhatComesNext) {
  CloudTabHistory history;
  history.Push(Entry(10, "a"));
  history.Unbind();
  EXPECT_EQ(Change::kUpdate, history.Apply({Entry(40, "a")}, 0).change);
  EXPECT_EQ(40, history.Get(1)->id);
}

TEST(CloudTabHistoryTest, FindsTheNearestEarlierAddressThatIsWanted) {
  CloudTabHistory history;
  const auto wanted = [](const GURL& url) { return url.path() != "/local"; };
  EXPECT_EQ(nullptr, history.LastAtOrBefore(wanted));
  history.Push(Entry(10, "a"));
  history.Push(Entry(11, "b"));
  history.Push(Entry(12, "local"));
  history.Push(Entry(13, "local"));
  EXPECT_EQ(11, history.LastAtOrBefore(wanted)->id);
  history.SetCurrent(1);
  EXPECT_EQ(10, history.LastAtOrBefore(wanted)->id);
  // Never one that is ahead.
  CloudTabHistory only_later;
  only_later.Push(Entry(20, "local"));
  only_later.Push(Entry(21, "b"));
  only_later.SetCurrent(1);
  EXPECT_EQ(nullptr, only_later.LastAtOrBefore(wanted));
}

}  // namespace
}  // namespace cloud_chrome::cloud_tabs
