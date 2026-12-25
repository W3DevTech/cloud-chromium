// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_secret_store.h"

#include <string>
#include <utility>

#include "base/files/file_path.h"
#include "base/strings/strcat.h"
#include "base/test/task_environment.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace cloud_chrome::local_agent {
namespace {

url::Origin Origin(const char* url) {
  return url::Origin::Create(GURL(url));
}

password_manager::PasswordString Password(const char16_t* value) {
  return password_manager::PasswordString(std::u16string(value));
}

Secret Typed(const std::string& program,
             const base::FilePath& profile,
             const char* url,
             const char16_t* value) {
  Secret secret;
  secret.program = program;
  secret.profile = profile;
  secret.origin = Origin(url);
  secret.value = Password(value);
  return secret;
}

TEST(AgentSecretStoreTest, TheSameSite) {
  const url::Origin bound = Origin("https://www.example.com");
  EXPECT_TRUE(IsSameSecretSite(bound, Origin("https://www.example.com/a?b")));
  EXPECT_TRUE(IsSameSecretSite(bound, Origin("https://login.example.com")));
  EXPECT_FALSE(IsSameSecretSite(bound, Origin("http://www.example.com")));
  EXPECT_FALSE(IsSameSecretSite(bound, Origin("https://www.example.com:444")));
  EXPECT_FALSE(IsSameSecretSite(bound, Origin("https://example.org")));
  // A public suffix is not a registered domain.
  EXPECT_FALSE(IsSameSecretSite(Origin("https://a.github.io"),
                                Origin("https://b.github.io")));
  EXPECT_FALSE(IsSameSecretSite(Origin("http://a.example.com"),
                                Origin("http://b.example.com")));
  EXPECT_FALSE(IsSameSecretSite(Origin("http://127.0.0.1:80"),
                                Origin("http://127.0.0.1:81")));
  EXPECT_FALSE(IsSameSecretSite(url::Origin(), url::Origin()));
}

TEST(AgentSecretStoreTest, AReferenceIsOfOneProgramAndProfile) {
  base::test::TaskEnvironment environment;
  SecretStore store;
  const base::FilePath profile(FILE_PATH_LITERAL("one"));
  const std::string ref =
      store.Add(Typed("p1", profile, "https://example.com", u"made-up"));
  EXPECT_TRUE(ref.starts_with("secret-"));
  EXPECT_EQ(39u, ref.size());
  EXPECT_TRUE(store.Find(ref, "p1", profile));
  EXPECT_FALSE(store.Find(ref, "p2", profile));
  EXPECT_FALSE(store.Find(ref, "p1", base::FilePath()));
  std::string found;
  EXPECT_TRUE(store.FindPassword("p1", profile,
                                 Origin("https://m.example.com"), &found));
  EXPECT_EQ(ref, found);
  EXPECT_FALSE(store.FindPassword("p1", profile, Origin("https://example.org"),
                                  &found));
  // The newest one for the site.
  const std::string second =
      store.Add(Typed("p1", profile, "https://example.com", u"newer"));
  EXPECT_NE(ref, second);
  EXPECT_TRUE(store.FindPassword("p1", profile, Origin("https://example.com"),
                                 &found));
  EXPECT_EQ(second, found);
  // A code is no password.
  Secret code = Typed("p1", profile, "https://code.test", u"493817");
  code.kind = mojom::AgentSecretKind::kCode;
  store.Add(std::move(code));
  EXPECT_FALSE(store.FindPassword("p1", profile, Origin("https://code.test"),
                                  &found));
}

TEST(AgentSecretStoreTest, GoneWhenDroppedOrUnused) {
  base::test::TaskEnvironment environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  SecretStore store;
  const base::FilePath one(FILE_PATH_LITERAL("one"));
  const base::FilePath two(FILE_PATH_LITERAL("two"));
  const std::string a =
      store.Add(Typed("p1", one, "https://a.test", u"made-up-a"));
  const std::string b =
      store.Add(Typed("p1", two, "https://a.test", u"made-up-b"));
  const std::string c =
      store.Add(Typed("p2", one, "https://a.test", u"made-up-c"));
  store.DropProgram("p1", one);
  EXPECT_FALSE(store.Find(a, "p1", one));
  EXPECT_TRUE(store.Find(b, "p1", two));
  EXPECT_TRUE(store.Find(c, "p2", one));
  store.DropProfile(two);
  EXPECT_FALSE(store.Find(b, "p1", two));

  // Eight hours unused; using it starts them again.
  environment.FastForwardBy(base::Hours(7));
  store.Touch(c);
  environment.FastForwardBy(base::Hours(7));
  EXPECT_TRUE(store.Find(c, "p2", one));
  environment.FastForwardBy(base::Hours(1));
  EXPECT_FALSE(store.Find(c, "p2", one));
  EXPECT_EQ(0u, store.size());

  store.Add(Typed("p1", one, "https://a.test", u"made-up-a"));
  store.Clear();
  EXPECT_EQ(0u, store.size());
}

TEST(AgentSecretStoreTest, AValueIsNotTriedForEver) {
  base::test::TaskEnvironment environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  SecretStore store;
  const base::FilePath profile(FILE_PATH_LITERAL("one"));
  for (size_t i = 0; i < SecretStore::kMaxTries; ++i) {
    EXPECT_TRUE(store.CountTry(profile, Origin("https://a.example.com"),
                               Password(u"made-up")));
  }
  // Under any name of the site, and after a Clear().
  store.Clear();
  EXPECT_FALSE(store.CountTry(profile, Origin("https://b.example.com"),
                              Password(u"made-up")));
  EXPECT_TRUE(store.CountTry(profile, Origin("https://b.example.com"),
                             Password(u"another")));
  EXPECT_TRUE(store.CountTry(profile, Origin("https://example.org"),
                             Password(u"made-up")));
  environment.FastForwardBy(SecretStore::kTriesWindow);
  EXPECT_TRUE(store.CountTry(profile, Origin("https://b.example.com"),
                             Password(u"made-up")));
}

// Only the tab an agent used is looked at (the browser tests have those):
// whatever is listed, another tab's address is saved as ever.
TEST(AgentSecretStoreTest, WithoutAMarkedTabNoAddressIsKeptOut) {
  SecretHideList list;
  list.Add("one", "a.test", "xkcd battery&1");
  list.Add("one", "a.test", "https://");
  const GURL url("https://a.test/in?p=xkcd+battery%261&next=https://b.test");
  EXPECT_FALSE(list.KeptOutOfRecords(nullptr, url, u"https://"));
  EXPECT_FALSE(list.IsKeptOutAddress(url));
  EXPECT_FALSE(list.IsKeptOutAddress(GURL("https://a.test/")));
}

TEST(AgentSecretStoreTest, SigningInTakesNoUnprovenPasswordAndTheNamedAccount) {
  base::test::TaskEnvironment environment;
  SecretStore store;
  const base::FilePath profile(FILE_PATH_LITERAL("one"));
  const url::Origin origin = Origin("https://a.example.com");
  auto add = [&](const std::u16string& username, bool unproven) {
    Secret secret;
    secret.program = "p";
    secret.profile = profile;
    secret.origin = origin;
    secret.username = username;
    secret.value = password_manager::PasswordString(u"made-up-" + username);
    secret.unproven = unproven;
    return store.Add(std::move(secret));
  };
  const std::string old = add(u"ada", false);
  const std::string fresh = add(u"ada", true);
  std::string ref;
  ASSERT_TRUE(store.FindPassword("p", profile, origin, &ref));
  EXPECT_EQ(old, ref);
  // By reference it is there all along.
  EXPECT_TRUE(store.Find(fresh, "p", profile));
  store.Prove(fresh);
  ASSERT_TRUE(store.FindPassword("p", profile, origin, &ref));
  EXPECT_EQ(fresh, ref);
  const std::string bob = add(u"Bob", false);
  ASSERT_TRUE(store.FindPassword("p", profile, origin, &ref, u"ADA"));
  EXPECT_EQ(fresh, ref);
  ASSERT_TRUE(store.FindPassword("p", profile, origin, &ref, u"bob"));
  EXPECT_EQ(bob, ref);
  EXPECT_FALSE(store.FindPassword("p", profile, origin, &ref, u"cyd"));
}

}  // namespace
}  // namespace cloud_chrome::local_agent
