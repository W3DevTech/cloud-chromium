// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_page.h"

#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/strings/string_number_conversions.h"
#include "base/test/values_test_util.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_protocol.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_url_policy.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/accessibility/ax_tree_update.h"
#include "url/gurl.h"

namespace cloud_chrome::local_agent {
namespace {

std::string Hidden(const SecretHideList& list,
                   std::string text,
                   bool is_field = false,
                   const std::string& site = "example.com") {
  list.Hide("Default", site, text, is_field);
  return text;
}

TEST(AgentSecretsTest, ReplacesByLength) {
  SecretHideList list;
  list.Add("Default", "example.com", "correct horse");
  list.Add("Default", "example.com", "4821");
  list.Add("Default", "example.com", "ab");
  EXPECT_EQ("xx[hidden]yy", Hidden(list, "xxcorrect horseyy"));
  EXPECT_EQ("?q=[hidden]&a", Hidden(list, "?q=correct+horse&a"));
  EXPECT_EQ("?q=[hidden]", Hidden(list, "?q=correct%20horse"));
  EXPECT_EQ("code [hidden].", Hidden(list, "code 4821."));
  EXPECT_EQ("order 148210", Hidden(list, "order 148210"));
  EXPECT_EQ("ab cab", Hidden(list, "ab cab"));
  EXPECT_EQ("[hidden]", Hidden(list, "ab", /*is_field=*/true));
  // Another site, and another profile.
  EXPECT_EQ("4821", Hidden(list, "4821", false, "other.test"));
  std::string other = "4821";
  list.Hide("Profile 2", "example.com", other, false);
  EXPECT_EQ("4821", other);
  list.Erase("Default");
  EXPECT_EQ("4821", Hidden(list, "4821"));
}

TEST(AgentSecretsTest, HidesOnlyWhatComesFromPages) {
  SecretHideList list;
  list.Add("Default", "example.com", "password1");
  base::Value value = base::test::ParseJson(R"({"pages": [{
      "pageId": "password1", "title": "password1", "url": "u?password1"}]})");
  list.HideIn("Default", "example.com", value);
  EXPECT_EQ(base::test::ParseJson(R"({"pages": [{
      "pageId": "password1", "title": "[hidden]", "url": "u?[hidden]"}]})"),
            value);
  EXPECT_EQ("example.com",
            SecretHideList::SiteOf(GURL("https://accounts.example.com/x")));
  EXPECT_EQ("127.0.0.1", SecretHideList::SiteOf(GURL("http://127.0.0.1:1/")));
}

// Blink writes a form's ! ' ( ) and ~ as escapes, which most encoders leave.
TEST(AgentSecretsTest, HidesEveryEncoding) {
  SecretHideList list;
  list.Add("Default", "example.com", "Pa!s'(w)~*d");
  EXPECT_EQ("?p=[hidden]&x",
            Hidden(list, "?p=Pa%21s%27%28w%29%7E*d&x"));
  EXPECT_EQ("?p=[hidden]", Hidden(list, "?p=Pa!s%27(w)%7e%2Ad"));
  EXPECT_EQ("[hidden]", Hidden(list, "Pa!s'(w)~*d"));
  list.Add("Default", "example.com", "one two+three");
  EXPECT_EQ("?p=[hidden]", Hidden(list, "?p=one+two%2Bthree"));
  EXPECT_EQ("/[hidden]/", Hidden(list, "/one%20two+three/"));
}

// A shorter value that starts a longer one must not leave the rest behind.
TEST(AgentSecretsTest, HidesTheLongerOfTwo) {
  SecretHideList list;
  list.Add("Default", "example.com", "hunter22");
  list.Add("Default", "example.com", "hunter22-and-more");
  EXPECT_EQ("a [hidden] b", Hidden(list, "a hunter22-and-more b"));
}

TEST(AgentSecretsTest, HidesEverythingOnceFull) {
  SecretHideList list;
  for (size_t i = 0; i <= SecretHideList::kMaxValues; ++i) {
    list.Add("Default", "example.com", "value " + base::NumberToString(i));
  }
  EXPECT_TRUE(list.IsFull("Default", "example.com"));
  EXPECT_EQ("[hidden]", Hidden(list, "anything"));
  // The first one is still listed, and other sites are as they were.
  EXPECT_EQ("anything", Hidden(list, "anything", false, "other.test"));
  EXPECT_FALSE(list.IsFull("Default", "other.test"));
  const std::string large(1000, 'x');
  for (int i = 0; i < 40; ++i) {
    list.Add("Default", "big.test", large + base::NumberToString(i));
  }
  EXPECT_TRUE(list.IsFull("Default", "big.test"));
}

TEST(AgentSecretsTest, HidesAddressesOfLinksAndRefusals) {
  SecretHideList list;
  list.Add("Default", "example.com", "password1");
  base::Value value = base::test::ParseJson(
      R"({"href": "u?password1", "refusedUrl": "v?password1"})");
  list.HideIn("Default", "example.com", value);
  EXPECT_EQ(base::test::ParseJson(
                R"({"href": "u?[hidden]", "refusedUrl": "v?[hidden]"})"),
            value);
}

ui::AXNodeData Node(int32_t id, std::vector<int32_t> children = {}) {
  ui::AXNodeData node;
  node.id = id;
  node.role = ax::mojom::Role::kGenericContainer;
  node.child_ids = std::move(children);
  return node;
}

TEST(AgentPageTest, StitchesFramesInReadingOrder) {
  std::vector<FrameLook> frames(2);
  frames[0].document_token = "MAIN";
  frames[0].tree_id = "main";
  frames[0].snapshot = mojom::AgentFrameSnapshot::New();
  ui::AXNodeData iframe = Node(2);
  iframe.AddStringAttribute(ax::mojom::StringAttribute::kChildTreeId, "child");
  frames[0].snapshot->tree.root_id = 1;
  frames[0].snapshot->tree.nodes = {Node(1, {2, 3}), iframe, Node(3)};
  frames[0].snapshot->element_ids = {2, 3};
  frames[1].document_token = "CHILD";
  frames[1].tree_id = "child";
  frames[1].snapshot = mojom::AgentFrameSnapshot::New();
  frames[1].snapshot->tree.root_id = 1;
  frames[1].snapshot->tree.nodes = {Node(1, {2}), Node(2)};
  frames[1].snapshot->element_ids = {2};
  frames[1].snapshot->filled_ids = {2};

  const StitchedLook look = StitchLooks(std::move(frames));
  ASSERT_EQ(5u, look.tree.nodes.size());
  EXPECT_EQ(1, look.tree.root_id);
  // The frame's nodes stand where the frame is.
  EXPECT_EQ((std::vector<int32_t>{2, 3}), look.tree.nodes[0].child_ids);
  EXPECT_EQ((std::vector<int32_t>{4}), look.tree.nodes[1].child_ids);
  EXPECT_EQ(4, look.tree.nodes[2].id);
  EXPECT_EQ(3, look.tree.nodes[4].id);
  EXPECT_EQ("MAIN-2", look.refs.at(2));
  EXPECT_EQ("CHILD-2", look.refs.at(5));
  EXPECT_FALSE(look.refs.contains(1));
  EXPECT_EQ((std::set<int32_t>{5}), look.filled);
}

TEST(AgentPageTest, PrunesWhatOnlyTakesUpRoom) {
  ui::AXTreeUpdate tree;
  tree.root_id = 1;
  ui::AXNodeData select = Node(3);
  select.role = ax::mojom::Role::kListBoxOption;
  std::vector<int32_t> options;
  for (int32_t id = 10; id < 90; ++id) {
    options.push_back(id);
  }
  ui::AXNodeData list = Node(4, options);
  list.role = ax::mojom::Role::kMenuListPopup;
  // Node 2 is a wrapper without a name, around node 4.
  tree.nodes = {Node(1, {2}), Node(2, {4}), list};
  for (int32_t id : options) {
    ui::AXNodeData option = Node(id);
    option.role = ax::mojom::Role::kMenuListOption;
    option.AddStringAttribute(ax::mojom::StringAttribute::kName, "o");
    if (id == 89) {
      option.AddBoolAttribute(ax::mojom::BoolAttribute::kSelected, true);
    }
    tree.nodes.push_back(std::move(option));
  }
  PruneForAgent(tree);
  ASSERT_FALSE(tree.nodes.empty());
  EXPECT_EQ((std::vector<int32_t>{4}), tree.nodes[0].child_ids);
  // The first sixty, the chosen one, and a line about the rest.
  EXPECT_EQ(2u + 61 + 1, tree.nodes.size());
  std::string last;
  for (const ui::AXNodeData& node : tree.nodes) {
    if (node.id == 90) {
      last = node.GetStringAttribute(ax::mojom::StringAttribute::kName);
    }
  }
  EXPECT_EQ("19 more options, not listed; select_option finds them by label",
            last);
}

TEST(AgentPageTest, ElementRefs) {
  std::string token;
  int32_t node = 0;
  EXPECT_TRUE(
      ParseElementRef(MakeElementRef("0A1B", 7), &token, &node));
  EXPECT_EQ("0A1B", token);
  EXPECT_EQ(7, node);
  for (const char* bad : {"", "-1", "x", "x-", "x-0", "x-y"}) {
    EXPECT_FALSE(ParseElementRef(bad, &token, &node)) << bad;
  }
}

std::optional<ActionRequest> Parse(const std::string& method,
                                   const std::string& params,
                                   bool with_generation = true) {
  Command command;
  command.method = method;
  command.params = base::test::ParseJsonDict(params);
  if (with_generation) {
    command.envelope.Set("expectedDocumentGeneration", 3);
  }
  return ParseAction(command);
}

TEST(AgentActionTest, Parses) {
  auto fill = Parse("page.element_fill",
                    R"({"target":{"ref":"a-1"},"value":"x"})");
  ASSERT_TRUE(fill);
  EXPECT_TRUE(fill->action->leave_field);
  EXPECT_EQ(3u, fill->document_generation);
  EXPECT_TRUE(Parse("page.element_press", R"({"key":"Shift+Tab"})"));
  EXPECT_FALSE(Parse("page.element_press", R"({"key":"a"})"));
  EXPECT_TRUE(Parse("page.scroll", R"({"direction":"up"})"));
  EXPECT_FALSE(Parse("page.scroll", R"({"direction":"back"})"));
  EXPECT_FALSE(Parse("page.element_click", "{}"));
  EXPECT_FALSE(Parse("page.element_click", R"({"target":{"ref":"a-1"}})",
                     /*with_generation=*/false));
  EXPECT_FALSE(Parse("page.element_select", R"({"target":{"ref":"a-1"}})"));
  EXPECT_FALSE(Parse("page.element_select",
                     R"({"target":{"ref":"a-1"},"value":"a","index":1})"));
  EXPECT_TRUE(Parse("page.element_select",
                    R"({"target":{"ref":"a-1"},"index":0})"));
  EXPECT_EQ(3, kProtocolVersion);
}

TEST(AgentUrlTest, PagesOutOfReach) {
  for (const char* url :
       {"https://passwords.google.com/", "https://chromewebstore.google.com./",
        "https://chrome.google.com/WebStore/x",
        "https://cloudchromium.w3dev.app/account"}) {
    EXPECT_TRUE(IsOutOfReachUrl(GURL(url))) << url;
    EXPECT_FALSE(IsAllowedAgentUrl(GURL(url))) << url;
  }
  EXPECT_FALSE(IsOutOfReachUrl(GURL("https://chrome.google.com/")));
  EXPECT_FALSE(IsOutOfReachUrl(GURL("https://accounts.google.com/")));
}

}  // namespace
}  // namespace cloud_chrome::local_agent
