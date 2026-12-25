// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_protocol.h"

#include <string>

#include "base/json/json_reader.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_url_policy.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace cloud_chrome::local_agent {
namespace {

using agent_control::Phase;

TEST(LocalAgentProtocolTest, SessionRequest) {
  auto parsed = ParseSessionRequest(
      R"({"protocolVersion":3,"clientName":"Claude","clientPid":7})");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ("Claude", parsed->client_name);
  EXPECT_EQ(7, parsed->client_pid);

  EXPECT_EQ(426, ParseSessionRequest(
                     R"({"protocolVersion":1,"clientName":"a","clientPid":1})")
                     .error()
                     .status);
  // A client that only reads is too old: a switch now lets an agent act.
  EXPECT_EQ(426, ParseSessionRequest(
                     R"({"protocolVersion":2,"clientName":"a","clientPid":1})")
                     .error()
                     .status);
  for (const char* body :
       {"", "[]", "{}", R"({"protocolVersion":3,"clientPid":1})",
        R"({"protocolVersion":3,"clientName":"","clientPid":1})",
        R"({"protocolVersion":3,"clientName":"a","clientPid":-1})"}) {
    EXPECT_EQ(400, ParseSessionRequest(body).error().status) << body;
  }
}

TEST(LocalAgentProtocolTest, Names) {
  const auto name = ParseName("  Plan   the TRIP ");
  ASSERT_TRUE(name.has_value());
  EXPECT_EQ(name->key, ParseName("plan the trip")->key);
  EXPECT_TRUE(ParseName(std::string(kMaxNameCharacters, 'a')).has_value());
  for (const std::string& bad :
       {std::string(), std::string("   "),
        std::string(kMaxNameCharacters + 1, 'a')}) {
    EXPECT_EQ("INVALID_NAME", ParseName(bad).error().code) << bad;
  }
}

TEST(LocalAgentProtocolTest, CreateRequestBody) {
  auto parsed = ParseCreateRequest(R"({"name":"a","profile":"Work"})");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(u"a", parsed->name.shown);
  EXPECT_EQ("Work", parsed->profile);
  EXPECT_FALSE(parsed->empty_profile);
  EXPECT_TRUE(
      ParseCreateRequest(R"({"name":"a","emptyProfile":true})")->empty_profile);
  for (const char* body : {"", "[]", R"({"name":"a","other":1})",
                           R"({"name":"a","profile":1})",
                           R"({"name":"a","emptyProfile":false})",
                           R"({"name":"a","profile":"b","emptyProfile":true})"}) {
    EXPECT_EQ("INVALID_ARGUMENT", ParseCreateRequest(body).error().code)
        << body;
  }
  EXPECT_EQ("INVALID_ARGUMENT",
            ParseCreateRequest(R"({"name":1})").error().code);
  for (const char* body : {"{}", R"({"name":""})"}) {
    EXPECT_EQ("INVALID_NAME", ParseCreateRequest(body).error().code) << body;
  }
}

TEST(LocalAgentProtocolTest, ProfileIds) {
  const std::string dir = "/data";
  const std::string id = ProfileId(dir, "Profile 1");
  EXPECT_EQ(10u, id.size());
  EXPECT_TRUE(id.starts_with("p-"));
  EXPECT_EQ(id, ProfileId(dir, "Profile 1"));
  EXPECT_NE(id, ProfileId(dir, "Profile 2"));
}

TEST(LocalAgentProtocolTest, Command) {
  constexpr char kGood[] =
      R"({"protocolVersion":"v1","requestId":"r","spaceId":"s",)"
      R"("method":"pages.list","expectedEpoch":1,)"
      R"("expectedRuntimeGeneration":1,"deadlineMs":5,"params":{}})";
  auto parsed = ParseCommand(kGood);
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ("pages.list", parsed->method);
  EXPECT_EQ("s", parsed->space_id);
  EXPECT_EQ(5u, parsed->deadline_ms);
  for (const char* body : {"x", "{}", R"({"protocolVersion":"v1"})"}) {
    EXPECT_FALSE(ParseCommand(body).has_value()) << body;
  }
}

TEST(LocalAgentProtocolTest, Admission) {
  EXPECT_EQ(Admission::kAllow, Admit("page.goto", Phase::kAgent, 1, 1));
  EXPECT_EQ(Admission::kStaleEpoch, Admit("page.goto", Phase::kAgent, 1, 2));
  EXPECT_EQ(Admission::kPersonInControl,
            Admit("page.snapshot", Phase::kPerson, 2, 2));
  EXPECT_EQ(Admission::kAllow, Admit("task.finish", Phase::kPerson, 1, 2));
  EXPECT_EQ(Admission::kSnapshotRequired,
            Admit("page.goto", Phase::kHandedBack, 3, 3));
  EXPECT_EQ(Admission::kSnapshotRequired,
            Admit("page.snapshot", Phase::kHandedBack, 1, 3));
  EXPECT_EQ(Admission::kAllow,
            Admit("page.snapshot", Phase::kHandedBack, 3, 3));
  // A page that waits for an answer cannot be looked at first.
  EXPECT_EQ(Admission::kAllow,
            Admit("page.dialog", Phase::kHandedBack, 3, 3));
  EXPECT_EQ(Admission::kStaleEpoch,
            Admit("page.dialog", Phase::kHandedBack, 1, 3));
  EXPECT_EQ(Admission::kAllow,
            Admit("task.interrupt", Phase::kHandedBack, 3, 3));
  // A task is made before the agent may look, to say it is waiting.
  EXPECT_EQ(Admission::kAllow, Admit("task.create", Phase::kHandedBack, 1, 3));
  EXPECT_EQ(Admission::kAllow, Admit("task.create", Phase::kPerson, 1, 3));
  EXPECT_EQ(Admission::kStaleEpoch,
            Admit("task.create", Phase::kAgent, 1, 3));
  EXPECT_EQ(Admission::kPersonInControl,
            Admit("task.interrupt", Phase::kPerson, 3, 3));
}

TEST(LocalAgentProtocolTest, NodesInReadingOrder) {
  const std::string long_name(kMaxNodeTextBytes + 50, 'a');
  auto node = [](int id, const std::string& role, const std::string& name,
                 base::ListValue children) {
    return base::DictValue()
        .Set("ref", base::DictValue().Set("nodeId", id))
        .Set("role", role)
        .Set("name", name)
        .Set("childIds", std::move(children));
  };
  base::DictValue snapshot;
  snapshot.Set("rootId", 1);
  // Listed out of order: the tree decides.
  snapshot.Set("nodes",
               base::ListValue()
                   .Append(node(4, "link", "second", base::ListValue()))
                   .Append(node(1, "rootWebArea", "page",
                                base::ListValue().Append(2).Append(4)))
                   .Append(node(3, "staticText", long_name, base::ListValue()))
                   .Append(node(2, "heading", "first",
                                base::ListValue().Append(3).Append(1))));
  const base::ListValue out = NodesInReadingOrder(snapshot);
  ASSERT_EQ(4u, out.size());
  std::string shape;
  for (const base::Value& item : out) {
    base::StrAppend(
        &shape, {*item.GetDict().FindString("role"), ":",
                 base::NumberToString(*item.GetDict().FindInt("depth")), " "});
  }
  EXPECT_EQ("rootWebArea:0 heading:1 staticText:2 link:1 ", shape);
  EXPECT_EQ(kMaxNodeTextBytes, out[2].GetDict().FindString("name")->size());
}

TEST(LocalAgentProtocolTest, ReceiptCacheKeepsTheLastOnes) {
  ReceiptCache cache;
  cache.Add("a", "body");
  EXPECT_TRUE(cache.Find("a")->receipt.empty());
  cache.Finish("a", "done");
  EXPECT_EQ("done", cache.Find("a")->receipt);
  EXPECT_EQ("body", cache.Find("a")->body);
  cache.Add("b", "body");
  cache.Remove("b");
  EXPECT_FALSE(cache.Find("b"));
  for (size_t i = 0; i < ReceiptCache::kSize; ++i) {
    cache.Add(base::NumberToString(i), "");
  }
  EXPECT_FALSE(cache.Find("a"));
  EXPECT_TRUE(cache.Find("0"));
}

TEST(LocalAgentUrlPolicyTest, OnlyWebAddressesAndTheBlankPage) {
  for (const char* url : {"http://example.com/", "https://example.com/a?b#c",
                          "http://127.0.0.1:8080/", "about:blank"}) {
    EXPECT_TRUE(IsAllowedAgentUrl(GURL(url))) << url;
  }
  for (const char* url :
       {"", "example.com", "chrome://version", "chrome-untrusted://print",
        "chrome-extension://abc/x.html", "devtools://devtools/bundled/a.html",
        "file:///etc/passwd", "data:text/html,a", "javascript:alert(1)",
        "view-source:https://example.com/", "blob:https://example.com/id",
        "filesystem:https://example.com/x", "ftp://example.com/",
        "ws://example.com/", "about:srcdoc", "about:blank#x",
        "https://user@example.com/", "https://user:pw@example.com/"}) {
    EXPECT_FALSE(IsAllowedAgentUrl(GURL(url))) << url;
  }
}

TEST(LocalAgentProtocolTest, SecretParameters) {
  auto parse = [](const std::string& method, const std::string& params) {
    auto command = ParseCommand(base::StrCat(
        {R"({"protocolVersion":"v1","requestId":"r1","spaceId":"s",)",
         R"("method":")", method,
         R"(","expectedEpoch":1,"expectedRuntimeGeneration":1,)",
         R"("expectedDocumentGeneration":2,"deadlineMs":1,"pageId":"p",)",
         R"("params":)", params, "}"}));
    EXPECT_TRUE(command.has_value()) << params;
    return ParseSecretRequest(*command);
  };
  for (const char* method : {"login.fill", "secret.ask", "secret.fill"}) {
    EXPECT_TRUE(IsSecretMethod(method)) << method;
  }

  auto login = parse("login.fill",
                     R"({"usernameRef":"d-1","passwordRef":"d-2",)"
                     R"("accountId":"a-1","reason":"why"})");
  ASSERT_TRUE(login);
  ASSERT_EQ(2u, login->fields.size());
  EXPECT_EQ(mojom::AgentSecretKind::kUsername, login->fields[0].kind);
  EXPECT_EQ("d-2", login->fields[1].ref);
  EXPECT_EQ("a-1", login->account_id);
  EXPECT_EQ("why", login->reason);
  EXPECT_EQ(2u, login->document_generation);
  EXPECT_FALSE(parse("login.fill", "{}"));
  EXPECT_FALSE(parse("login.fill", R"({"usernameRef":1})"));
  auto named = parse("login.fill",
                     R"({"passwordRef":"d-2","username":"bob@work.test"})");
  ASSERT_TRUE(named);
  EXPECT_EQ("bob@work.test", named->username);
  EXPECT_FALSE(parse("login.fill", R"({"passwordRef":"d-2","username":7})"));

  auto ask = parse(
      "secret.ask",
      R"({"kind":"password","fields":[{"ref":"d-1","kind":"password"},)"
      R"({"ref":"d-2","kind":"password"}],"problem":"refused",)"
      R"("replaces":"secret-1"})");
  ASSERT_TRUE(ask);
  EXPECT_EQ(SecretRequest::Ask::kPassword, ask->ask);
  EXPECT_TRUE(ask->refused);
  EXPECT_EQ("secret-1", ask->replaces);
  for (const char* bad :
       {R"({"fields":[{"ref":"d-1","kind":"password"}]})",
        R"({"kind":"password","fields":[]})",
        R"({"kind":"password","fields":[{"ref":"d-1","kind":"username"}]})",
        R"({"kind":"code","fields":[{"ref":"d-1","kind":"password"}]})",
        R"({"kind":"card","fields":[{"ref":"d-1","kind":"password"}]})",
        R"({"kind":"password","fields":[{"ref":"d-1","kind":"password"}],)"
        R"("problem":"other"})"}) {
    EXPECT_FALSE(parse("secret.ask", bad)) << bad;
  }
  EXPECT_TRUE(parse("secret.fill",
                    R"({"secretRef":"secret-1",)"
                    R"("fields":[{"ref":"d-1","kind":"code"}]})"));
  EXPECT_FALSE(parse("secret.fill",
                     R"({"fields":[{"ref":"d-1","kind":"code"}]})"));
}

TEST(LocalAgentProtocolTest, SecretStatusAndProgramId) {
  auto parse = [](const std::string& params) {
    auto command = ParseCommand(base::StrCat(
        {R"({"protocolVersion":"v1","requestId":"r1","spaceId":"s",)",
         R"("method":"secret.get","expectedEpoch":1,)",
         R"("expectedRuntimeGeneration":1,"deadlineMs":1,"params":)", params,
         "}"}));
    EXPECT_TRUE(command.has_value()) << params;
    return ParseSecretStatus(*command);
  };
  auto status = parse(R"({"askId":"ask-1","waitMs":25000,"withdraw":true})");
  ASSERT_TRUE(status);
  EXPECT_EQ("ask-1", status->ask_id);
  EXPECT_EQ(kMaxSecretWait, status->wait);
  EXPECT_TRUE(status->withdraw);
  EXPECT_FALSE(parse("{}"));
  EXPECT_FALSE(parse(R"({"askId":"ask-1","waitMs":25001})"));
  EXPECT_FALSE(parse(R"({"askId":"ask-1","waitMs":-1})"));

  const std::string id(32, 'a');
  auto session = ParseSessionRequest(base::StrCat(
      {R"({"protocolVersion":3,"clientName":"a","clientPid":1,"programId":")",
       id, R"("})"}));
  ASSERT_TRUE(session.has_value());
  EXPECT_EQ(id, session->program_id);
  for (const std::string& bad :
       {std::string("short"), std::string(32, 'A'), std::string(33, 'a')}) {
    EXPECT_FALSE(
        ParseSessionRequest(base::StrCat(
                                {R"({"protocolVersion":3,"clientName":"a",)",
                                 R"("clientPid":1,"programId":")", bad,
                                 R"("})"}))
            .has_value())
        << bad;
  }
}

}  // namespace
}  // namespace cloud_chrome::local_agent
