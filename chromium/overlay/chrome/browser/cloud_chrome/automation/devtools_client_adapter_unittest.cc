// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/devtools_client_adapter.h"

#include <optional>
#include <string>
#include <utility>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted.h"
#include "base/memory/ref_counted_memory.h"
#include "base/test/test_future.h"
#include "content/public/browser/devtools_agent_host.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::automation {

namespace {

using Adapter = DevToolsClientAdapter;

class FakeDevToolsAgentHost final : public content::DevToolsAgentHost {
 public:
  FakeDevToolsAgentHost() = default;

  std::string CreateIOStreamFromData(
      scoped_refptr<base::RefCountedMemory>) override {
    return {};
  }

  bool AttachClient(content::DevToolsAgentHostClient* client) override {
    if (client_) {
      return false;
    }
    client_ = client;
    return true;
  }

  bool DetachClient(content::DevToolsAgentHostClient* client) override {
    if (client != client_) {
      return false;
    }
    client_ = nullptr;
    return true;
  }

  bool IsAttached() override { return client_ != nullptr; }

  void DispatchProtocolMessage(content::DevToolsAgentHostClient* client,
                               base::span<const uint8_t> message) override {
    DCHECK_EQ(client, client_);
    last_message_.assign(reinterpret_cast<const char*>(message.data()),
                         message.size());
  }

  void InspectElement(content::RenderFrameHost*, int, int) override {}
  std::string GetId() override { return "fake-target"; }
  std::string GetParentId() override { return {}; }
  std::string GetOpenerId() override { return {}; }
  bool CanAccessOpener() override { return true; }
  std::string GetOpenerFrameId() override { return {}; }
  std::string GetParentFrameId() override { return {}; }
  content::WebContents* GetWebContents() override { return nullptr; }
  content::BrowserContext* GetBrowserContext() override { return nullptr; }
  void DisconnectWebContents() override {}
  void ConnectWebContents(content::WebContents*) override {}
  std::string GetType() override {
    return content::DevToolsAgentHost::kTypeTab;
  }
  std::string GetTitle() override { return {}; }
  std::string GetDescription() override { return {}; }
  GURL GetURL() override { return {}; }
  GURL GetFaviconURL() override { return {}; }
  std::string GetFrontendURL() override { return {}; }
  bool Activate() override { return true; }
  bool Close() override { return true; }
  void Reload() override {}
  base::TimeTicks GetLastActivityTime() override { return {}; }
  content::RenderProcessHost* GetProcessHost() override { return nullptr; }
  content::StoragePartition* GetStoragePartition() override { return nullptr; }
  void ForceDetachAllSessions() override {}

  const std::string& last_message() const { return last_message_; }

 protected:
  ~FakeDevToolsAgentHost() override = default;

 private:
  raw_ptr<content::DevToolsAgentHostClient> client_ = nullptr;
  std::string last_message_;
};

struct EventObserver {
  void OnEvent(std::string method, base::DictValue params) {
    event_method = std::move(method);
    const std::string* value = params.FindString("value");
    if (value) {
      event_value = *value;
    } else {
      event_value.reset();
    }
  }

  std::string event_method;
  std::optional<std::string> event_value;
};

TEST(DevToolsClientAdapterTest, SendsCommandAndResolvesReply) {
  scoped_refptr<FakeDevToolsAgentHost> host =
      base::MakeRefCounted<FakeDevToolsAgentHost>();
  Adapter adapter(host);
  ASSERT_TRUE(adapter.Attach());

  base::test::TestFuture<Adapter::CommandResult> result;
  std::optional<int> command_id = adapter.SendCommand(
      "Runtime.enable", base::DictValue(), result.GetCallback());
  ASSERT_TRUE(command_id);
  EXPECT_EQ(*command_id, 1);
  EXPECT_EQ(host->last_message(), R"({"id":1,"method":"Runtime.enable"})");

  constexpr char kReply[] = R"({"id":1,"result":{"enabled":true}})";
  adapter.DispatchProtocolMessage(host.get(),
                                  base::as_byte_span(std::string(kReply)));

  ASSERT_TRUE(result.IsReady());
  Adapter::CommandResult resolved = result.Take();
  ASSERT_TRUE(resolved.has_value());
  EXPECT_TRUE(resolved->FindBool("enabled").value_or(false));
}

TEST(DevToolsClientAdapterTest, ForwardsEventsWithoutConsumingReplies) {
  scoped_refptr<FakeDevToolsAgentHost> host =
      base::MakeRefCounted<FakeDevToolsAgentHost>();
  EventObserver observer;
  Adapter adapter(host, base::BindRepeating(&EventObserver::OnEvent,
                                            base::Unretained(&observer)));
  ASSERT_TRUE(adapter.Attach());

  constexpr char kEvent[] =
      R"({"method":"Runtime.consoleAPICalled","params":{"value":"ok"}})";
  adapter.DispatchProtocolMessage(host.get(),
                                  base::as_byte_span(std::string(kEvent)));

  EXPECT_EQ(observer.event_method, "Runtime.consoleAPICalled");
  ASSERT_TRUE(observer.event_value);
  EXPECT_EQ(*observer.event_value, "ok");
}

TEST(DevToolsClientAdapterTest, FailsOutstandingCommandWhenTargetCloses) {
  scoped_refptr<FakeDevToolsAgentHost> host =
      base::MakeRefCounted<FakeDevToolsAgentHost>();
  Adapter adapter(host);
  ASSERT_TRUE(adapter.Attach());

  base::test::TestFuture<Adapter::CommandResult> result;
  ASSERT_TRUE(adapter.SendCommand("Page.enable", base::DictValue(),
                                  result.GetCallback()));

  adapter.AgentHostClosed(host.get());

  ASSERT_TRUE(result.IsReady());
  Adapter::CommandResult failed = result.Take();
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Adapter::ErrorCode::kDetachedTarget);
  EXPECT_FALSE(adapter.attached());
}

TEST(DevToolsClientAdapterTest, ReportsProtocolErrorsAndRejectsAfterClose) {
  scoped_refptr<FakeDevToolsAgentHost> host =
      base::MakeRefCounted<FakeDevToolsAgentHost>();
  Adapter adapter(host);
  ASSERT_TRUE(adapter.Attach());

  base::test::TestFuture<Adapter::CommandResult> result;
  ASSERT_TRUE(adapter.SendCommand("Runtime.evaluate", base::DictValue(),
                                  result.GetCallback()));
  constexpr char kError[] =
      R"({"id":1,"error":{"code":-32601,"message":"not found"}})";
  adapter.DispatchProtocolMessage(host.get(),
                                  base::as_byte_span(std::string(kError)));

  Adapter::CommandResult failed = result.Take();
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Adapter::ErrorCode::kProtocolError);
  EXPECT_EQ(failed.error().protocol_code, -32601);
  EXPECT_EQ(failed.error().message, "not found");

  adapter.Close();
  base::test::TestFuture<Adapter::CommandResult> after_close;
  EXPECT_FALSE(adapter.SendCommand("Runtime.enable", base::DictValue(),
                                   after_close.GetCallback()));
  ASSERT_TRUE(after_close.IsReady());
  EXPECT_EQ(after_close.Take().error().code, Adapter::ErrorCode::kNotAttached);
}

}  // namespace

}  // namespace cloud_chrome::automation
