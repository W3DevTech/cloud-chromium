// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// A local agent clicking and typing in a real browser, over its real socket, in
// a Space window that is not on screen.

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "base/strings/strcat.h"
#include "base/test/bind.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/test_future.h"
#include "base/test/values_test_util.h"
#include "chrome/browser/apps/app_service/app_registry_cache_waiter.h"
#include "chrome/browser/apps/link_capturing/link_capturing_feature_test_support.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_dialogs.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_page.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_browsertest_base.h"
#include "chrome/browser/net/profile_network_context_service.h"
#include "chrome/browser/net/profile_network_context_service_factory.h"
#include "chrome/browser/ssl/ssl_client_certificate_selector.h"
#include "chrome/browser/web_applications/test/os_integration_test_override_impl.h"
#include "chrome/browser/web_applications/test/web_app_install_test_utils.h"
#include "chrome/common/cloud_chrome/agent_actions.mojom.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/javascript_dialogs/tab_modal_dialog_manager.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/client_certificate_delegate.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "net/ssl/client_cert_identity_test_util.h"
#include "net/ssl/client_cert_store.h"
#include "net/ssl/ssl_server_config.h"
#include "net/test/test_data_directory.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_provider.h"
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/ui_base_features.h"
#include "ui/compositor/compositor.h"
#include "ui/events/event.h"
#include "ui/views/corewm/tooltip_controller.h"
#include "ui/views/test/widget_test.h"
#include "ui/views/widget/any_widget_observer.h"
#include "ui/views/widget/widget.h"
#include "ui/wm/public/tooltip_client.h"

namespace cloud_chrome::local_agent {
namespace {

// A profile with one certificate to choose from.
class OneCertificateStore : public net::ClientCertStore {
 public:
  void GetClientCerts(
      scoped_refptr<const net::SSLCertRequestInfo> cert_request_info,
      ClientCertListCallback callback) override {
    base::ScopedAllowBlockingForTesting allow_blocking;
    net::ClientCertIdentityList identities;
    identities.push_back(net::FakeClientCertIdentity::CreateFromCertAndKeyFiles(
        net::GetTestCertsDirectory(), "client_1.pem", "client_1.pk8"));
    std::move(callback).Run(std::move(identities));
  }
};

std::unique_ptr<net::ClientCertStore> OneCertificate() {
  return std::make_unique<OneCertificateStore>();
}

class AgentActionsTest : public LocalAgentBrowserTest {
 protected:
  // A Space of an agent with a test page, and what the agent last saw of it.
  void Start(const std::string& path = "/act") {
    TurnOn();
    client_ = Connect();
    ASSERT_TRUE(CreateSpace(*client_));
    page_ = Open(*client_, Url(path));
    ASSERT_TRUE(Committed(Url(path)));
    Look();
  }

  // The node of the last look that is named `name` and can be acted on.
  base::DictValue Node(const std::string& name) {
    const std::string ref = Ref(name);
    if (const base::ListValue* nodes =
            look_.FindListByDottedPath("result.snapshot.nodes")) {
      for (const base::Value& value : *nodes) {
        if (Field(value.GetDict(), "ref") == ref) {
          return value.GetDict().Clone();
        }
      }
    }
    return base::DictValue();
  }

  int Frames() {
    return Eval("document.querySelectorAll('iframe').length").ExtractInt();
  }

  void Look() {
    look_ = Snapshot(*client_, page_);
    ASSERT_EQ("applied", Field(look_, "status")) << Text(look_);
  }

  // The ref of the first element named `name` that is not just its text.
  std::string Ref(const std::string& name) {
    const base::ListValue* nodes =
        look_.FindListByDottedPath("result.snapshot.nodes");
    if (nodes) {
      for (const base::Value& value : *nodes) {
        const base::DictValue& node = value.GetDict();
        const std::string role = Field(node, "role");
        if (Field(node, "name") == name && node.FindString("ref") &&
            role != "staticText" && role != "labelText") {
          return *node.FindString("ref");
        }
      }
    }
    ADD_FAILURE() << "no element " << name << " in " << Text(look_);
    return std::string();
  }

  std::string ActEnvelope(const std::string& method, base::DictValue params) {
    const int generation =
        ListedPage(*client_, page_).FindInt("documentGeneration").value_or(0);
    base::DictValue command =
        base::test::ParseJsonDict(
            Envelope(*client_, method, std::move(params), page_));
    command.Set("expectedDocumentGeneration", generation);
    return base::WriteJson(command).value_or("");
  }

  base::DictValue Act(const std::string& method, base::DictValue params) {
    return Post(*client_, "/product/commands",
                ActEnvelope(method, std::move(params)))
        .Dict();
  }

  static base::DictValue Target(const std::string& ref) {
    return base::DictValue().Set("target", base::DictValue().Set("ref", ref));
  }

  base::DictValue Click(const std::string& name) {
    return Act("page.element_click", Target(Ref(name)));
  }
  base::DictValue Fill(const std::string& name, const std::string& value) {
    return Act("page.element_fill", Target(Ref(name)).Set("value", value));
  }
  base::DictValue Press(const std::string& key) {
    return Act("page.element_press", Param("key", key));
  }

  static std::string Status(const base::DictValue& receipt) {
    return Field(receipt, "status") == "applied" &&
                   !receipt.FindStringByDottedPath("result.refused")
               ? std::string("applied")
               : Text(receipt);
  }
  static std::string Reason(const base::DictValue& receipt) {
    const std::string reason = Field(receipt, "failure.reason");
    return reason.empty() ? Text(receipt) : reason;
  }

  content::EvalJsResult Eval(const std::string& script) {
    return content::EvalJs(AgentContents(), script,
                           content::EXECUTE_SCRIPT_NO_USER_GESTURE);
  }

  bool Waits(const std::string& condition) {
    return base::test::RunUntil(
        [&] { return Eval(condition).ExtractBool(); });
  }

  bool AgentWindowIsVisible() {
    return AgentWindow()->GetWindow()->IsVisible();
  }

  void ShowAndHide() {
    ui::BaseWindow* window = AgentWindow()->GetWindow();
    window->ShowInactive();
    ASSERT_TRUE(base::test::RunUntil([&] { return window->IsVisible(); }));
    ASSERT_TRUE(Waits("document.visibilityState == 'visible'"));
    window->Hide();
    ASSERT_TRUE(base::test::RunUntil([&] { return !window->IsVisible(); }));
  }

  mojo::AssociatedRemote<mojom::AgentActions> Renderer() {
    mojo::AssociatedRemote<mojom::AgentActions> remote;
    AgentContents()
        ->GetPrimaryMainFrame()
        ->GetRemoteAssociatedInterfaces()
        ->GetInterface(&remote);
    return remote;
  }

  static int NodeOf(const std::string& ref) {
    int id = 0;
    base::StringToInt(ref.substr(ref.rfind('-') + 1), &id);
    return id;
  }

  // Everything an agent does on the test page.
  void DoesEveryAction() {
    EXPECT_EQ("applied", Status(Click("Press me")));
    EXPECT_EQ("click true", Eval("log.find(l => l.startsWith('click'))"));
    EXPECT_EQ(true, Eval("document.hasFocus()"));

    base::DictValue filled = Fill("Name", "Ada Lovelace");
    ASSERT_EQ("applied", Status(filled));
    EXPECT_EQ(true, filled.FindBoolByDottedPath("result.verified"));
    EXPECT_EQ("Ada Lovelace", Field(filled, "result.actual"));
    EXPECT_EQ("Ada Lovelace", Eval("document.getElementById('name').value"));
    // Real keys, one at a time.
    EXPECT_EQ(12, Eval("keys"));
    // Left, so that the field was checked.
    EXPECT_EQ(true, Eval("log.includes('change name')"));
    EXPECT_EQ("", Eval("document.activeElement.id"));

    EXPECT_EQ("applied", Status(Fill("Notes", "one\ntwo")));
    EXPECT_EQ("one\ntwo", Eval("document.getElementById('notes').value"));
    EXPECT_EQ("applied", Status(Fill("Editor", "rich text")));
    EXPECT_EQ("rich text", Eval("document.getElementById('ed').textContent"));
    // Longer texts go in at once.
    const std::string long_text(1000, 'x');
    EXPECT_EQ("applied", Status(Fill("Notes", long_text)));
    EXPECT_EQ(long_text, Eval("document.getElementById('notes').value"));
    EXPECT_EQ("applied", Status(Fill("Day", "2026-12-31")));
    EXPECT_EQ("2026-12-31", Eval("document.getElementById('day').value"));

    const std::string fruit = Ref("Fruit");
    EXPECT_EQ("applied", Status(Act("page.element_select",
                                    Target(fruit).Set("label", "Banana"))));
    EXPECT_EQ("b", Eval("document.getElementById('fruit').value"));
    EXPECT_EQ("applied", Status(Act("page.element_select",
                                    Target(fruit).Set("index", 0))));
    EXPECT_EQ("a", Eval("document.getElementById('fruit').value"));
    EXPECT_EQ("disabled", Reason(Act("page.element_select",
                                     Target(fruit).Set("value", "c"))));
    EXPECT_EQ("option_not_found", Reason(Act("page.element_select",
                                             Target(fruit).Set("value", "z"))));
    EXPECT_EQ("not_select", Reason(Act("page.element_select",
                                       Target(Ref("Name")).Set("value", "z"))));

    base::DictValue left = Target(Ref("Query")).Set("value", "trains");
    left.Set("leaveField", false);
    EXPECT_EQ("applied", Status(Act("page.element_fill", std::move(left))));
    EXPECT_EQ("query", Eval("document.activeElement.id"));
    EXPECT_EQ("applied", Status(Press("Backspace")));
    EXPECT_EQ("train", Eval("document.getElementById('query').value"));
    EXPECT_EQ("applied", Status(Press("Enter")));
    EXPECT_EQ(true, Eval("log.includes('submit')"));
    EXPECT_EQ("applied", Status(Press("Tab")));
    EXPECT_NE("query", Eval("document.activeElement.id"));

    EXPECT_EQ("applied", Status(Act("page.scroll", base::DictValue().Set(
                                                       "direction", "down"))));
    EXPECT_EQ(true, Eval("scrollY > 100"));
    EXPECT_EQ("applied", Status(Act("page.scroll",
                                    Target(Ref("Box")).Set("direction",
                                                           "down"))));
    EXPECT_EQ(true, Eval("document.getElementById('box').scrollTop > 0"));

    // A frame of the same origin, with its own refs.
    EXPECT_EQ("applied", Status(Click("In frame")));
    EXPECT_TRUE(Waits("log.includes('frame click')"));
    EXPECT_EQ("applied", Status(Fill("Framed", "inside")));
  }

  std::unique_ptr<Client> client_;
  std::string page_;
  base::DictValue look_;
};

IN_PROC_BROWSER_TEST_F(AgentActionsTest, ActsInAWindowNeverShown) {
  Start();
  views::AnyWidgetObserver widgets{views::test::AnyWidgetTestPasskey()};
  std::vector<std::string> shown;
  widgets.set_shown_callback(base::BindLambdaForTesting(
      [&](views::Widget* widget) { shown.push_back(widget->GetName()); }));
  ASSERT_FALSE(AgentWindowIsVisible());
  DoesEveryAction();
  EXPECT_FALSE(AgentWindowIsVisible());
  EXPECT_EQ(std::vector<std::string>(), shown);
  // The page draws while an action runs, and goes on to.
  const int drawn = Eval("frames_drawn").ExtractInt();
  EXPECT_EQ("applied", Status(Click("Press me")));
  EXPECT_TRUE(Waits("frames_drawn > " + base::NumberToString(drawn)));
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, ActsInAWindowShownAndHidden) {
  Start();
  ShowAndHide();
  Look();
  DoesEveryAction();
  EXPECT_FALSE(AgentWindowIsVisible());
  const int drawn = Eval("frames_drawn").ExtractInt();
  EXPECT_TRUE(Waits("frames_drawn > " + base::NumberToString(drawn + 3)));
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, SaysWhatItDidNotDo) {
  Start();
  const size_t windows = GlobalBrowserCollection::GetInstance()->GetSize();
  views::AnyWidgetObserver widgets{views::test::AnyWidgetTestPasskey()};
  std::vector<std::string> shown;
  widgets.set_shown_callback(base::BindLambdaForTesting(
      [&](views::Widget* widget) { shown.push_back(widget->GetName()); }));

  EXPECT_EQ("disabled", Reason(Click("Off")));
  EXPECT_EQ("obscured", Reason(Click("Covered")));
  EXPECT_EQ("file_needed", Reason(Click("Upload: No file chosen")));
  EXPECT_EQ("wrong_field", Reason(Click("Fruit")));
  EXPECT_EQ("not_editable", Reason(Fill("Press me", "x")));
  // A file chooser asked for by script.
  EXPECT_TRUE(content::ExecJs(AgentContents(),
                              "document.querySelector('[type=file]').click()"));
  EXPECT_TRUE(content::ExecJs(AgentContents(),
                              "document.getElementById('fruit').showPicker(); "
                              "0"));

  base::DictValue vault = Click("Vault");
  EXPECT_EQ("not_for_agents", Field(vault, "result.refused")) << Text(vault);
  EXPECT_EQ(Url("/act"), AgentContents()->GetLastCommittedURL().spec());

  EXPECT_EQ("not_for_agents",
            Reason(Run(*client_, "page.goto",
                       Param("url", "https://passwords.google.com/"), page_)));
  EXPECT_EQ("not_for_agents",
            Reason(Run(*client_, "pages.create",
                       Param("url", "https://chromewebstore.google.com/"))));
  // Sent there by the site, and asked for a password by the browser.
  EXPECT_EQ("not_for_agents",
            Reason(Run(*client_, "page.goto", Param("url", Url("/vault")),
                       page_)));
  EXPECT_EQ("http_sign_in",
            Reason(Run(*client_, "page.goto", Param("url", Url("/signin")),
                       page_)));
  EXPECT_FALSE(AgentWindowIsVisible());
  EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
  EXPECT_EQ(std::vector<std::string>(), shown);
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, RefsAreOfOneDocument) {
  Start();
  const std::string ref = Ref("Press me");
  EXPECT_LE(ref.size(), 64u);
  // A change of address within the document keeps them.
  ASSERT_TRUE(content::ExecJs(AgentContents(),
                              "history.pushState(0, '', '/act?later')"));
  EXPECT_EQ("applied", Status(Act("page.element_click", Target(ref))));
  EXPECT_EQ("REF_STALE",
            Field(Act("page.element_click", Target("0123-4")), "errorCode"));
  ASSERT_TRUE(ui_test_utils::NavigateToURL(AgentWindow(), GURL(Url("/act"))));
  EXPECT_EQ("REF_STALE",
            Field(Act("page.element_click", Target(ref)), "errorCode"));
  // An element that is gone from the document it was in.
  Look();
  const std::string again = Ref("Press me");
  ASSERT_TRUE(content::ExecJs(AgentContents(),
                              "document.querySelector('button').remove()"));
  EXPECT_EQ("gone", Reason(Act("page.element_click", Target(again))));
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, PasswordsStayHidden) {
  Start();
  // What the agent types into a password field it is not told again.
  base::DictValue filled = Fill("Password", "made-up-by-agent");
  ASSERT_EQ("applied", Status(filled));
  EXPECT_EQ(true, filled.FindBoolByDottedPath("result.verified"));
  EXPECT_FALSE(filled.FindStringByDottedPath("result.actual"));
  EXPECT_EQ("", Field(Node("Repeat"), "value"));
  EXPECT_EQ("applied", Status(Fill("Repeat", "made-up-by-agent")));
  Look();
  // But that something is there it can tell.
  EXPECT_EQ("[hidden]", Field(Node("Password"), "value")) << Text(look_);
  EXPECT_EQ(std::string::npos,
            Text(look_).find("\"value\":\"made-up-by-agent\""));
  EXPECT_EQ(std::string::npos, Text(look_).find("\xE2\x80\xA2"));

  // As the person typing it: not what the agent put there.
  ASSERT_TRUE(content::ExecJs(AgentContents(),
                              "pw.value = 'correct horse'; pw2.value = ''; "
                              "pw.dispatchEvent(new Event('input'))"));
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find("correct horse")) << Text(look_);
  EXPECT_NE(std::string::npos, Text(look_).find("You typed [hidden]"));
  EXPECT_EQ("[hidden]", Field(Node("Password"), "value")) << Text(look_);
  EXPECT_EQ("", Field(Node("Repeat"), "value"));
  // Shown as text, it is still a password field.
  EXPECT_EQ("applied", Status(Click("Show")));
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find("correct horse")) << Text(look_);
  // Waiting for it would answer a guess.
  EXPECT_NE("applied",
            Field(Run(*client_, "page.wait_for",
                      base::DictValue().Set("text", "correct horse").Set(
                          "timeoutMs", 500),
                      page_),
                  "status"));
  // Nothing of the agent's beside it.
  EXPECT_EQ("secret_in_form", Reason(Fill("Repeat", "guess")));
  // A key that would change it empties it first.
  ASSERT_TRUE(content::ExecJs(AgentContents(), "pw.focus()"));
  EXPECT_EQ("applied", Status(Press("Backspace")));
  EXPECT_EQ("", Eval("pw.value"));
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, WhatThePersonTypedStaysHidden) {
  Start();
  Bar(*client_)->Takeover();
  WaitForPhase(*client_, agent_control::Phase::kPerson);
  EXPECT_TRUE(Waits("!document.hasFocus()"));
  // Typed, left and sent on to a page that shows it, before Hand back.
  ASSERT_TRUE(content::ExecJs(
      AgentContents(), "pw.focus(); pw.value = 'xkcd-battery'; pw.blur()"));
  ASSERT_TRUE(ui_test_utils::NavigateToURL(AgentWindow(),
                                           GURL(Url("/echo?xkcd-battery"))));
  Bar(*client_)->HandBack();
  WaitForPhase(*client_, agent_control::Phase::kHandedBack);
  RefreshEpoch(*client_);
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find("xkcd-battery")) << Text(look_);
  EXPECT_NE(std::string::npos, Text(look_).find("Signed in with [hidden]"));
  EXPECT_EQ("Welcome [hidden]",
            Field(ListedPage(*client_, page_), "title"));
}

// Take over in the middle of typing: it stops at once, and is not told as done
// or as not done.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, TakeOverStopsTyping) {
  Start();
  const std::string text(200, 'a');
  const std::string envelope = ActEnvelope(
      "page.element_fill", Target(Ref("Name")).Set("value", text));
  TestConnection typing(service()->socket_path());
  typing.Send(BuildRequest("POST", "/product/commands", client_->token,
                           envelope));
  ASSERT_TRUE(Waits("document.getElementById('name').value.length > 3"));
  Bar(*client_)->Takeover();
  WaitForPhase(*client_, agent_control::Phase::kPerson);
  const base::DictValue answer =
      OffThread([&] { return typing.ReadResponse(); }).Dict();
  EXPECT_EQ("unknown", Field(answer, "status")) << Text(answer);
  EXPECT_EQ("OUTCOME_UNKNOWN", Field(answer, "errorCode"));
  const int length =
      Eval("document.getElementById('name').value.length").ExtractInt();
  EXPECT_LT(length, 200);
  base::PlatformThread::Sleep(base::Milliseconds(500));
  EXPECT_EQ(length, Eval("document.getElementById('name').value.length"));
  // And nothing more while the person has it.
  EXPECT_EQ("person_in_control",
            Field(Act("page.element_press", Param("key", "Tab")),
                  "refusal.reason"));
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, StopStopsTyping) {
  Start();
  const std::string envelope = ActEnvelope(
      "page.element_fill",
      Target(Ref("Name")).Set("value", std::string(200, 'a')));
  TestConnection typing(service()->socket_path());
  typing.Send(BuildRequest("POST", "/product/commands", client_->token,
                           envelope));
  ASSERT_TRUE(Waits("document.getElementById('name').value.length > 3"));
  content::WebContents* contents = AgentContents();
  Bar(*client_)->Stop();
  EXPECT_EQ("stopped_by_user", EndReason(*client_));
  const int length = content::EvalJs(
                         contents,
                         "document.getElementById('name').value.length")
                         .ExtractInt();
  EXPECT_LT(length, 200);
  base::PlatformThread::Sleep(base::Milliseconds(500));
  EXPECT_EQ(length, content::EvalJs(
                        contents,
                        "document.getElementById('name').value.length"));
}

// The frame goes away inside a handler of an event the action sends, which
// frees the renderer class in the middle of its own call.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, FramesThatRemoveThemselves) {
  Start("/gone?date");
  for (const char* kind :
       {"date", "change", "password", "keydown", "backspace"}) {
    SCOPED_TRACE(kind);
    ASSERT_TRUE(content::ExecJs(AgentContents(), "0"));
    if (std::string(kind) != "date") {
      ASSERT_EQ("applied",
                Field(Run(*client_, "page.goto",
                          Param("url", Url(std::string("/gone?") + kind)),
                          page_),
                      "status"));
      ASSERT_TRUE(Waits("document.querySelector('iframe') != null && "
                        "document.querySelector('iframe').contentDocument."
                        "querySelector('input') != null"));
      Look();
    }
    base::DictValue answer;
    if (std::string(kind) == "backspace") {
      ASSERT_EQ("applied", Status(Click("Field")));
      answer = Press("Backspace");
    } else {
      answer = Fill("Field", std::string(kind) == "password" ||
                                     std::string(kind) == "keydown"
                                 ? "abc"
                                 : "2026-12-31");
    }
    // The action may have happened; the browser is told either way.
    EXPECT_NE("", Field(answer, "status")) << Text(answer);
    EXPECT_TRUE(Waits("document.querySelector('iframe') == null"));
  }
  // The renderer is still there.
  Look();
}

// Take over between press and release sends the release, whose handler may
// remove the frame.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, CancelWhenTheReleaseRemovesTheFrame) {
  Start("/gone?release");
  const int button = NodeOf(Ref("Field"));
  content::RenderFrameHost* child =
      content::ChildFrameAt(AgentContents()->GetPrimaryMainFrame(), 0);
  ASSERT_TRUE(child);
  mojo::AssociatedRemote<mojom::AgentActions> renderer;
  child->GetRemoteAssociatedInterfaces()->GetInterface(&renderer);
  auto action = mojom::AgentAction::New();
  action->kind = mojom::AgentActionKind::kClick;
  action->node_id = button;
  renderer->Act(std::move(action), base::DoNothing());
  // While the press is being handled, so that this comes before the release.
  base::PlatformThread::Sleep(base::Milliseconds(100));
  renderer->Cancel();
  EXPECT_TRUE(Waits("document.querySelector('iframe') == null"));
  Look();
}

// A cookie notice is often a frame of another site, over the whole page.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, SaysThatAnotherSitesFrameIsInTheWay) {
  Start();
  const std::string own = Url("/title1.html");
  const std::string other =
      embedded_test_server()->GetURL("consent.test", "/title1.html").spec();
  for (const auto& [address, reason] :
       {std::pair(own, "obscured"), std::pair(other, "obscured_by_frame")}) {
    SCOPED_TRACE(address);
    ASSERT_TRUE(content::ExecJs(
        AgentContents(),
        content::JsReplace(R"(new Promise(done => {
          document.querySelector('#notice')?.remove();
          const notice = document.createElement('iframe');
          notice.id = 'notice';
          notice.style = 'position:fixed;inset:0;width:100%;height:100%';
          notice.onload = () => requestAnimationFrame(
              () => requestAnimationFrame(done));
          notice.src = $1;
          document.body.append(notice);
        }))",
                           address)));
    Look();
    EXPECT_EQ(reason, Reason(Click("Press me")));
  }
}

// With tooltips for keyboard focus on, which they are not unless somebody turns
// the feature on.
class AgentTooltipTest : public AgentActionsTest {
 private:
  base::test::ScopedFeatureList features_{features::kKeyboardAccessibleTooltip};
};

// Focus from a key press asks for a tooltip, which would be a window.
IN_PROC_BROWSER_TEST_F(AgentTooltipTest, FocusShowsNoTooltip) {
  Start("/states");
  views::AnyWidgetObserver widgets{views::test::AnyWidgetTestPasskey()};
  std::vector<std::string> shown;
  widgets.set_shown_callback(base::BindLambdaForTesting(
      [&](views::Widget* widget) { shown.push_back(widget->GetName()); }));
  auto tab_to_the_link = [&] {
    ASSERT_TRUE(content::ExecJs(AgentContents(),
                                "document.getElementById('two').focus()"));
    ASSERT_EQ("applied", Status(Press("Tab")));
    ASSERT_EQ("Tipped", Eval("document.activeElement.textContent"));
    base::RunLoop loop;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, loop.QuitClosure(), base::Seconds(3));
    loop.Run();
  };
  // Never shown, and shown once and hidden again.
  for (const bool shown_before : {false, true}) {
    SCOPED_TRACE(shown_before);
    if (shown_before) {
      ShowAndHide();
    }
    shown.clear();
    tab_to_the_link();
    EXPECT_EQ(std::vector<std::string>(), shown);
    EXPECT_FALSE(AgentWindowIsVisible());
  }
  // With the window on screen the same key does show one, so the watch works.
  AgentWindow()->GetWindow()->ShowInactive();
  ASSERT_TRUE(Waits("document.visibilityState == 'visible'"));
  shown.clear();
  tab_to_the_link();
  EXPECT_THAT(shown, testing::Contains("TooltipAura"));
}

// Nothing draws the frames of a window that is never shown. The page must not be
// slowed down for that, or a menu that opens with an animation takes half a
// minute.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, AnimationsKeepTheirPace) {
  Start("/states");
  // Milliseconds for 30 frames that each change the page.
  auto frames = [&] {
    return Eval("new Promise(done => {"
                "  const start = performance.now();"
                "  let left = 30;"
                "  const step = () => {"
                "    document.body.style.paddingTop = left + 'px';"
                "    if (left-- > 0) requestAnimationFrame(step);"
                "    else done(performance.now() - start);"
                "  };"
                "  requestAnimationFrame(step);"
                "})")
        .ExtractDouble();
  };
  // Never shown, and shown once and hidden again.
  for (const bool shown_before : {false, true}) {
    SCOPED_TRACE(shown_before);
    if (shown_before) {
      ShowAndHide();
    }
    ASSERT_EQ("applied", Status(Press("Tab")));
    // The first run uses up the frames that may go undrawn.
    EXPECT_LT(frames(), 8000);
    base::RunLoop rest;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, rest.QuitClosure(), base::Seconds(3));
    rest.Run();
    EXPECT_LT(frames(), 8000);
    EXPECT_FALSE(AgentWindowIsVisible());
  }
}

// The person's mouse was over the page before they left the Space, so what the
// agent's mouse passes there would show a tooltip, and the window with it.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, TheMouseShowsNoTooltip) {
  Start("/states");
  views::AnyWidgetObserver widgets{views::test::AnyWidgetTestPasskey()};
  std::vector<std::string> shown;
  widgets.set_shown_callback(base::BindLambdaForTesting(
      [&](views::Widget* widget) { shown.push_back(widget->GetName()); }));
  aura::Window* view = AgentContents()->GetContentNativeView();
  // Straight to the controller: a Wayland desktop without a mouse says that no
  // window has it, which would take back an event sent through the window.
  auto mouse_is_over = [](aura::Window* window) {
    ui::MouseEvent event(ui::EventType::kMouseMoved, gfx::Point(9, 9),
                         gfx::Point(9, 9), base::TimeTicks::Now(), 0, 0);
    ui::Event::DispatcherApi(&event).set_target(window);
    static_cast<views::corewm::TooltipController*>(
        wm::GetTooltipClient(window->GetRootWindow()))
        ->OnMouseEvent(&event);
  };
  auto pass_the_link = [&] {
    ASSERT_EQ("applied", Status(Click("Terms")));
    ASSERT_EQ("applied", Status(Click("Tipped")));
    base::RunLoop loop;
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, loop.QuitClosure(), base::Seconds(2));
    loop.Run();
  };
  AgentWindow()->GetWindow()->ShowInactive();
  ASSERT_TRUE(Waits("document.visibilityState == 'visible'"));
  mouse_is_over(view);
  shown.clear();
  pass_the_link();
  EXPECT_THAT(shown, testing::Contains("TooltipAura"));

  AgentWindow()->GetWindow()->Hide();
  ASSERT_TRUE(base::test::RunUntil([&] { return !AgentWindowIsVisible(); }));
  // Drawn while hidden, as for a picture of the Space.
  view->GetHost()->compositor()->SetVisible(true);
  // A page opened since, under where the mouse was last.
  page_ = Open(*client_, Url("/states"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return AgentContents()->GetContentNativeView() != view &&
           !AgentContents()->IsLoading();
  }));
  Look();
  view = AgentContents()->GetContentNativeView();
  mouse_is_over(view);
  EXPECT_TRUE(view->IsVisible());
  shown.clear();
  pass_the_link();
  EXPECT_EQ(std::vector<std::string>(), shown);
  EXPECT_FALSE(AgentWindowIsVisible());
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, TextGoesOnlyToTheFieldNamed) {
  Start("/states");
  base::DictValue wrapped = Fill("Wrapped", "ed");
  EXPECT_EQ("focus_moved", Reason(wrapped));
  EXPECT_EQ(0, Eval("shortcuts"));
  // Stopped part way: said, with how far it got.
  base::DictValue split = Fill("Digit one", "493817");
  EXPECT_EQ("focus_moved", Reason(split)) << Text(split);
  EXPECT_EQ(true, split.FindBoolByDottedPath("failure.inputSent"));
  EXPECT_EQ(1, split.FindIntByDottedPath("failure.typed"));
  EXPECT_EQ(6, split.FindIntByDottedPath("failure.of"));
  EXPECT_EQ("4", Eval("one.value"));
}

// A search box that is loaded when it is first used takes the place of the one
// the page came with, at any key.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, GoesOnInTheFieldThatReplacesTheOne) {
  for (const int at : {0, 1, 5, 12}) {
    for (const int focus_after : {0, 100}) {
      SCOPED_TRACE(testing::Message() << at << " " << focus_after);
      if (at == 0 && focus_after == 0) {
        Start("/act");
      }
      ASSERT_TRUE(content::ExecJs(
          AgentContents(),
          content::JsReplace(R"(
            document.body.innerHTML =
                '<form onsubmit="return false"><input name=q type=search ' +
                'aria-label=Find></form>';
            const old = document.querySelector('input');
            window.replace = () => {
              const next = old.cloneNode();
              next.value = old.value;
              old.replaceWith(next);
              setTimeout(() => next.focus(), $2);
            };
            if ($1 == 0) old.onfocus = () => { old.onfocus = null; replace(); };
            else old.oninput = () => { if (old.value.length == $1) replace(); };
          )",
                             at, focus_after)));
      Look();
      base::DictValue typed = Fill("Find", "Ada Lovelace");
      EXPECT_EQ("applied", Status(typed)) << Text(typed);
      EXPECT_EQ("Ada Lovelace", Eval("document.querySelector('input').value"));
    }
  }
  // Another field that gets the focus is not taken for it.
  for (const char* other : {"name=other type=search", "name=q type=password",
                            "name=q type=search value=x"}) {
    SCOPED_TRACE(other);
    ASSERT_TRUE(content::ExecJs(
        AgentContents(),
        content::JsReplace(R"(
          document.body.innerHTML = '<input name=q type=search aria-label=Find>';
          const old = document.querySelector('input');
          old.oninput = () => {
            document.body.innerHTML = '<input ' + $1 + '>';
            document.querySelector('input').focus();
          };
        )",
                           other)));
    Look();
    base::DictValue typed = Fill("Find", "Ada");
    EXPECT_EQ("focus_moved", Reason(typed)) << Text(typed);
    EXPECT_EQ(1, typed.FindIntByDottedPath("failure.typed"));
  }
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, SaysTheStateOfControls) {
  Start("/states");
  EXPECT_EQ("false", Field(Node("Terms"), "checked"));
  EXPECT_EQ("true", Field(Node("Offers"), "checked"));
  EXPECT_EQ(true, Node("Grey").FindBool("disabled"));
  EXPECT_EQ(Url("/title1.html"), Field(Node("Booking"), "href"));
  EXPECT_EQ(false, Node("Size").FindBool("expanded"));
  ASSERT_EQ("applied", Status(Click("Terms")));
  Look();
  EXPECT_EQ("true", Field(Node("Terms"), "checked"));
  base::DictValue sold_out = Act("page.element_select",
                                 Target(Ref("Size")).Set("label", "M"));
  EXPECT_EQ("disabled", Reason(sold_out));
  EXPECT_EQ("M", Field(sold_out, "failure.option"));
  // A long list does not push the end of the page out of the look.
  EXPECT_NE(std::string::npos, Text(look_).find("more options, not listed"));
  EXPECT_FALSE(Ref("Far end").empty());
  EXPECT_EQ(std::string::npos, Text(look_).find("Country 2000"));
  EXPECT_EQ("applied", Status(Act("page.element_select",
                                  Target(Ref("Country"))
                                      .Set("label", "Country 2000"))));
}

// A look taken while a submit is on its way says that it shows the page before.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, SaysThatThePageIsStillLoading) {
  Start("/states");
  base::DictValue sent = Click("Place order");
  EXPECT_EQ(true, sent.FindBoolByDottedPath("result.navigating"))
      << Text(sent);
  Look();
  EXPECT_EQ(true, look_.FindBoolByDottedPath("result.page.loading"))
      << Text(look_);
  EXPECT_EQ(true, ListedPage(*client_, page_).FindBool("loading"));
  ASSERT_TRUE(Committed(Url("/slow")));
  Look();
  EXPECT_FALSE(look_.FindBoolByDottedPath("result.page.loading"));
}

// What the agent sent last still arrives when it finishes by itself.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, FinishingLeavesTheLastPageLoading) {
  Start("/states");
  content::WebContents* contents = AgentContents();
  base::DictValue sent = Click("Place order");
  ASSERT_EQ(true, sent.FindBoolByDottedPath("result.navigating")) << Text(sent);
  Run(*client_, "task.finish", base::DictValue(), "", CreateTask(*client_));
  EXPECT_EQ("task_finished", EndReason(*client_));
  EXPECT_TRUE(contents->IsLoading());
  EXPECT_TRUE(content::WaitForLoadStop(contents));
  EXPECT_EQ(GURL(Url("/slow")), contents->GetLastCommittedURL());
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, StopStopsTheLastPageLoading) {
  Start("/states");
  content::WebContents* contents = AgentContents();
  ASSERT_EQ("applied", Status(Click("Place order")));
  Bar(*client_)->Stop();
  EXPECT_EQ("stopped_by_user", EndReason(*client_));
  EXPECT_TRUE(
      base::test::RunUntil([&] { return !contents->IsLoading(); }));
  EXPECT_EQ(GURL(Url("/states")), contents->GetLastCommittedURL());
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, SaysThatADownloadWasRefused) {
  Start("/states");
  base::DictValue clicked = Click("Invoice");
  std::string said = Field(clicked, "result.refused");
  // Or a moment later, with the next look.
  EXPECT_TRUE(base::test::RunUntil([&] {
    if (said.empty()) {
      Look();
      said = Field(look_, "result.page.refused");
    }
    return !said.empty();
  }));
  EXPECT_EQ("download", said);
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, WatchingItOpensATabAndNoWindow) {
  Start("/states");
  AgentWindow()->GetWindow()->ShowInactive();
  ASSERT_TRUE(Waits("document.visibilityState == 'visible'"));
  const size_t windows = GlobalBrowserCollection::GetInstance()->GetSize();
  const int tabs = AgentWindow()->GetTabStripModel()->count();
  base::DictValue opened = Click("Booking");
  EXPECT_FALSE(Field(opened, "result.opened.pageId").empty()) << Text(opened);
  EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
  EXPECT_EQ(tabs + 1, AgentWindow()->GetTabStripModel()->count());
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, KeepsRefusalsForTheNextLook) {
  Start("/states");
  // A tab that opens after the click was answered is found in the list.
  ASSERT_EQ("applied", Status(Click("Later")));
  std::string later;
  EXPECT_TRUE(base::test::RunUntil([&] {
    for (const std::string& id : ListedPages(*client_)) {
      if (Field(ListedPage(*client_, id), "openerPageId") == page_) {
        later = id;
      }
    }
    return !later.empty();
  }));
  // What a page opened by the agent ran into.
  for (const auto& [path, reason] :
       {std::pair{"/signin", "http_sign_in"},
        std::pair{"/vault", "not_for_agents"}}) {
    const std::string page = Open(*client_, Url(path));
    std::string said;
    EXPECT_TRUE(base::test::RunUntil([&] {
      said = Field(ListedPage(*client_, page), "refused");
      return !said.empty();
    })) << path;
    EXPECT_EQ(reason, said);
  }
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, AnotherTabsRefusalIsNotThisPages) {
  Start("/poll");
  const std::string other = Open(*client_, Url("/act"));
  ASSERT_TRUE(Committed(Url("/act")));
  for (int i = 0; i < 3; ++i) {
    base::DictValue answer =
        Run(*client_, "page.goto", Param("url", Url("/states")), other);
    EXPECT_EQ("applied", Field(answer, "status")) << Text(answer);
  }
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, ParksTheWindowWhenTheAgentLeaves) {
  Start();
  BrowserWindowInterface* window = AgentWindow();
  EXPECT_TRUE(service()->IsDrawnForAgentForTesting(window));
  Bar(*client_)->Stop();
  EXPECT_EQ("stopped_by_user", EndReason(*client_));
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return !service()->IsDrawnForAgentForTesting(window); }));
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, ParksTheWindowAfterTheTaskFinished) {
  Start();
  BrowserWindowInterface* window = AgentWindow();
  const std::string task = CreateTask(*client_);
  Run(*client_, "task.finish", base::DictValue(), "", task);
  EXPECT_EQ("task_finished", EndReason(*client_));
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return !service()->IsDrawnForAgentForTesting(window); }));
}

// A page kept for Back must not come back still thinking it has the focus.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, APageComeBackHasNoEmulatedFocus) {
  Start("/states");
  ASSERT_EQ("applied", Status(Click("Terms")));
  EXPECT_EQ(true, Eval("document.hasFocus()"));
  ASSERT_TRUE(content::ExecJs(
      AgentContents(), "addEventListener('pageshow', "
                       "e => window.came_back = e.persisted)"));
  ASSERT_EQ("applied", Status(Click("Onward")));
  ASSERT_TRUE(Committed(Url("/act")));
  Bar(*client_)->Takeover();
  WaitForPhase(*client_, agent_control::Phase::kPerson);
  AgentContents()->GetController().GoBack();
  ASSERT_TRUE(content::WaitForLoadStop(AgentContents()));
  ASSERT_EQ(Url("/states"), AgentContents()->GetLastCommittedURL().spec());
  EXPECT_TRUE(Waits("!document.hasFocus()"));
}

// Passwords typed in a tab the person opens while in control.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, ATabThePersonOpensHidesToo) {
  Start();
  Bar(*client_)->Takeover();
  WaitForPhase(*client_, agent_control::Phase::kPerson);
  ASSERT_TRUE(ui_test_utils::NavigateToURLWithDisposition(
      AgentWindow(), GURL(Url("/act")),
      WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP));
  ASSERT_TRUE(content::ExecJs(
      AgentContents(), "pw.focus(); pw.value = 'second-tab-pw'; pw.blur()"));
  ASSERT_TRUE(ui_test_utils::NavigateToURL(AgentWindow(),
                                           GURL(Url("/echo?second-tab-pw"))));
  Bar(*client_)->HandBack();
  WaitForPhase(*client_, agent_control::Phase::kHandedBack);
  RefreshEpoch(*client_);
  const base::DictValue listed = Run(*client_, "pages.list");
  EXPECT_EQ(std::string::npos, Text(listed).find("second-tab-pw"))
      << Text(listed);
}

// Nothing typed elsewhere is kept.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, OrdinaryTabsKeepNothing) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(Url("/act"))));
  content::WebContents* contents =
      browser()->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(
      contents, "pw.focus(); pw.value = 'my own bank'; pw.blur(); "
                "pw.value = ''"));
  mojo::AssociatedRemote<mojom::AgentActions> renderer;
  contents->GetPrimaryMainFrame()->GetRemoteAssociatedInterfaces()->GetInterface(
      &renderer);
  base::test::TestFuture<const std::vector<std::string>&, bool> typed;
  renderer->TakeTypedSecrets(typed.GetCallback());
  EXPECT_EQ(std::vector<std::string>(), std::get<0>(typed.Get()));
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, APageCannotGrowTheHideList) {
  Start();
  ASSERT_TRUE(content::ExecJs(
      AgentContents(),
      "for (let i = 0; i < 150; ++i) { pw.value = 'made up ' + i; pw.focus(); "
      "pw.blur(); }"));
  base::PlatformThread::Sleep(base::Milliseconds(500));
  base::DictValue answer = Snapshot(*client_, page_);
  EXPECT_EQ("too_many_passwords", Reason(answer)) << Text(answer);
  // Nothing of the site is let through either.
  EXPECT_EQ("[hidden]", Field(ListedPage(*client_, page_), "title"));
}

// Each of these would put something on the person's screen, or wait for them.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, RefusedFeaturesShowNothing) {
  Start("/features");
  const size_t windows = GlobalBrowserCollection::GetInstance()->GetSize();
  views::AnyWidgetObserver widgets{views::test::AnyWidgetTestPasskey()};
  std::vector<std::string> shown;
  widgets.set_shown_callback(base::BindLambdaForTesting(
      [&](views::Widget* widget) { shown.push_back(widget->GetName()); }));
  for (const char* button : {"Passkey", "Federated", "Print", "Full screen",
                             "Small window"}) {
    EXPECT_EQ("applied", Field(Click(button), "status")) << button;
  }
  EXPECT_EQ("file_needed", Field(Click("Folder"), "result.refused"));
  EXPECT_TRUE(Waits("log.includes('folder no')"));
  EXPECT_TRUE(Waits("log.includes('small NotSupportedError')"));
  // The page stays when a link would open another program.
  EXPECT_EQ("other_program", Field(Click("Write to us"), "result.refused"));
  EXPECT_EQ(Url("/features"), AgentContents()->GetLastCommittedURL().spec());
  EXPECT_EQ("applied", Field(Click("Email"), "status"));
  EXPECT_EQ("applied", Status(Fill("Full name", "Ada")));
  EXPECT_TRUE(Waits("log.includes('passkey no')"));
  EXPECT_TRUE(Waits("log.includes('print returned')"));
  // A sign-in that fails is only said to have after a random wait, on purpose.
  EXPECT_EQ(false, Eval("log.includes('fedcm yes')"));
  // "Leave this page?" is not asked.
  EXPECT_EQ("applied", Field(Click("Leave"), "status"));
  EXPECT_TRUE(Committed(Url("/title1.html")));
  EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
  EXPECT_FALSE(AgentWindowIsVisible());
  EXPECT_FALSE(AgentWindow()->GetWindow()->IsFullscreen());
  EXPECT_EQ(std::vector<std::string>(), shown);
}

// The switch goes off, or the program goes away, in the middle of typing.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, EndingTheSessionStopsTyping) {
  Start();
  for (const bool switch_off : {false, true}) {
    SCOPED_TRACE(switch_off);
    if (switch_off) {
      client_ = Connect();
      ASSERT_TRUE(CreateSpace(*client_));
      page_ = Open(*client_, Url("/act"));
      ASSERT_TRUE(Committed(Url("/act")));
      Look();
    }
    const std::string envelope = ActEnvelope(
        "page.element_fill",
        Target(Ref("Name")).Set("value", std::string(200, 'a')));
    TestConnection typing(service()->socket_path());
    typing.Send(BuildRequest("POST", "/product/commands", client_->token,
                             envelope));
    ASSERT_TRUE(Waits("document.getElementById('name').value.length > 3"));
    content::WebContents* contents = AgentContents();
    if (switch_off) {
      local_state()->SetBoolean(prefs::kCloudChromeLocalAgentEnabled, false);
    } else {
      Leave(*client_);
    }
    base::PlatformThread::Sleep(base::Milliseconds(100));
    const int length = content::EvalJs(
                           contents,
                           "document.getElementById('name').value.length")
                           .ExtractInt();
    EXPECT_LT(length, 200);
    base::PlatformThread::Sleep(base::Milliseconds(500));
    EXPECT_EQ(length, content::EvalJs(
                          contents,
                          "document.getElementById('name').value.length"));
  }
}

// Step 0 of the design: filling the way the secure card will, without focus.
IN_PROC_BROWSER_TEST_F(AgentActionsTest, FillsWithoutFocus) {
  Start();
  const int password = NodeOf(Ref("Password"));
  for (const char* window : {"never shown", "shown and hidden"}) {
    if (std::string(window) != "never shown") {
      ShowAndHide();
    }
    auto renderer = Renderer();
    base::test::TestFuture<const std::string&, bool> filled;
    std::vector<mojom::AgentSecretFieldPtr> fields;
    fields.push_back(mojom::AgentSecretField::New(
        password, mojom::AgentSecretKind::kPassword, window,
        /*saved=*/false));
    // For another document than the one the frame shows, nothing is filled.
    base::test::TestFuture<const std::string&, bool> stale;
    std::vector<mojom::AgentSecretFieldPtr> again;
    again.push_back(fields[0].Clone());
    renderer->FillSecrets("0123456789ABCDEF0123456789ABCDEF",
                          std::move(again), stale.GetCallback());
    EXPECT_EQ("gone", stale.Get<0>()) << window;
    EXPECT_NE(std::string(window), Eval("pw.value").ExtractString());
    renderer->FillSecrets(AgentContents()
                              ->GetPrimaryMainFrame()
                              ->GetDocumentToken()
                              .ToString(),
                          std::move(fields), filled.GetCallback());
    EXPECT_EQ("", filled.Get<0>()) << window;
    EXPECT_EQ(window, Eval("pw.value"));
    EXPECT_EQ("", Eval("document.activeElement.id"));
    EXPECT_EQ(true, Eval("log.includes('input pw')"));
    EXPECT_EQ(true, Eval("log.includes('change pw')"));
    LOG(INFO) << "STEP0|fill|" << window << "|ok";
  }
}

// New tabs and dialogs: each in a window never shown and in one that was
// shown and hidden.
class AgentTabsTest : public AgentActionsTest {
 protected:
  // Runs `body` twice, the second time after the window has been on screen,
  // and says that nothing came up over either.
  void InBothWindowStates(const std::string& path,
                          base::RepeatingClosure body) {
    Start(path);
    const size_t windows = GlobalBrowserCollection::GetInstance()->GetSize();
    for (const char* state : {"never shown", "shown and hidden"}) {
      SCOPED_TRACE(state);
      if (std::string(state) != "never shown") {
        ASSERT_EQ("applied", Field(Run(*client_, "page.goto",
                                       Param("url", Url(path)), page_),
                                   "status"));
        ASSERT_TRUE(Committed(Url(path)));
        ShowAndHide();
        Look();
      }
      views::AnyWidgetObserver widgets{views::test::AnyWidgetTestPasskey()};
      std::vector<std::string> shown;
      widgets.set_shown_callback(base::BindLambdaForTesting(
          [&](views::Widget* widget) { shown.push_back(widget->GetName()); }));
      body.Run();
      EXPECT_FALSE(AgentWindowIsVisible());
      EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
      EXPECT_EQ(std::vector<std::string>(), shown);
    }
  }

  int Tabs() { return AgentWindow()->GetTabStripModel()->count(); }

  // The tab a command opened, as the answer says it.
  static std::string Opened(const base::DictValue& receipt) {
    return Field(receipt, "result.opened.pageId");
  }

  // Makes `page` the one that Look() and the actions are about.
  void Work(const std::string& page) {
    page_ = page;
    ASSERT_TRUE(base::test::RunUntil([&] {
      return !AgentContents()->IsLoading() &&
             !AgentContents()->GetLastCommittedURL().is_empty();
    }));
    Look();
  }

  base::DictValue Answer(const base::DictValue& dialog,
                         const std::string& action,
                         std::optional<std::string> text = std::nullopt) {
    base::DictValue params;
    params.Set("dialogId", Field(dialog, "dialogId"));
    params.Set("action", action);
    if (text) {
      params.Set("text", *text);
    }
    return Act("page.dialog", std::move(params));
  }

  static base::DictValue DialogOf(const base::DictValue& receipt,
                                  const std::string& path = "result.dialog") {
    const base::DictValue* dialog = receipt.FindDictByDottedPath(path);
    return dialog ? dialog->Clone() : base::DictValue();
  }
};

IN_PROC_BROWSER_TEST_F(AgentTabsTest, LinksAndPopupsBecomeTabsOfTheSpace) {
  InBothWindowStates(
      "/tabs", base::BindLambdaForTesting([&] {
        const std::string opener = page_;
        for (const auto& [name, has_opener] :
             {std::pair{"New tab", false}, std::pair{"Loose tab", false},
              std::pair{"Pop up", true}}) {
          SCOPED_TRACE(name);
          const int tabs = Tabs();
          base::DictValue clicked = Click(name);
          const std::string opened = Opened(clicked);
          ASSERT_FALSE(opened.empty()) << Text(clicked);
          EXPECT_FALSE(clicked.FindStringByDottedPath("result.refused"));
          EXPECT_EQ(tabs + 1, Tabs());
          // In front of the hidden window, whatever size it asked for.
          EXPECT_EQ(has_opener, AgentContents()->HasOpener());
          EXPECT_EQ(opener,
                    Field(ListedPage(*client_, opened), "openerPageId"));
          EXPECT_TRUE(AgentPage::FromWebContents(AgentContents()));
          // Held like any tab of the agent's, and read like one.
          EXPECT_TRUE(spaces::SpaceBrowserService::IsAgentHeldContents(
              AgentContents()));
          Work(opened);
          EXPECT_FALSE(AgentWindowIsVisible());
          EXPECT_EQ("applied", Field(Run(*client_, "page.close",
                                         base::DictValue(), opened),
                                     "status"));
          page_ = opener;
          ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() == tabs; }));
          Look();
        }
      }));
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, SignsInThroughAProvidersPopup) {
  InBothWindowStates(
      "/tabs", base::BindLambdaForTesting([&] {
        const std::string opener = page_;
        const int tabs = Tabs();
        const std::string popup = Opened(Click("Sign in with Provider"));
        ASSERT_FALSE(popup.empty());
        Work(popup);
        base::DictValue done = Click("Continue as Ada");
        EXPECT_EQ("applied", Field(done, "status")) << Text(done);
        EXPECT_EQ(true, done.FindBoolByDottedPath("result.closed"))
            << Text(done);
        page_ = opener;
        ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() == tabs; }));
        EXPECT_TRUE(Waits("log.includes('signed in')"));
        EXPECT_EQ(std::vector<std::string>{opener}, ListedPages(*client_));
        Look();
      }));
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, TheLastTabClosingItselfLeavesAnEmptyOne) {
  Start("/tabs");
  const std::string popup = Opened(Click("Pop up"));
  ASSERT_FALSE(popup.empty());
  ASSERT_EQ(
      "applied",
      Field(Run(*client_, "page.close", base::DictValue(), page_), "status"));
  ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() == 1; }));
  Work(popup);
  base::DictValue closed = Click("Close me");
  EXPECT_EQ(true, closed.FindBoolByDottedPath("result.closed")) << Text(closed);
  EXPECT_TRUE(base::test::RunUntil([&] {
    return Tabs() == 1 &&
           AgentContents()->GetLastCommittedURL().spec() == "about:blank";
  }));
  ASSERT_TRUE(AgentWindow());
  EXPECT_EQ(std::vector<std::string>(), ListedPages(*client_));
  const std::string again = Open(*client_, Url("/tabs"));
  EXPECT_FALSE(again.empty());
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, OpensNoMoreThanTwentyTabs) {
  Start("/tabs");
  const std::string opener = page_;
  while (Tabs() < spaces::SpaceBrowserService::kMaxAgentTabs) {
    Open(*client_, Url("/title1.html"));
  }
  for (const char* name : {"New tab", "Pop up"}) {
    base::DictValue clicked = Click(name);
    EXPECT_EQ("too_many_tabs", Field(clicked, "result.refused"))
        << Text(clicked);
    EXPECT_FALSE(Field(clicked, "result.refusedUrl").empty());
    EXPECT_TRUE(Opened(clicked).empty());
    EXPECT_EQ(spaces::SpaceBrowserService::kMaxAgentTabs, Tabs());
    Look();
  }
}

// What is closed to agents is closed in a tab a page opens too.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, ATabToWhatIsClosedToAgentsLoadsNothing) {
  Start("/tabs");
  base::DictValue clicked = Click("Vault tab");
  ASSERT_EQ("applied", Field(clicked, "status")) << Text(clicked);
  const std::string opened = Opened(clicked);
  ASSERT_FALSE(opened.empty()) << Text(clicked);
  // The tab is there, and says why it stayed empty. Said once, so each listing
  // counts.
  std::string said;
  EXPECT_TRUE(base::test::RunUntil([&] {
    said = Field(ListedPage(*client_, opened), "refused");
    return !said.empty();
  }));
  EXPECT_EQ("not_for_agents", said);
  EXPECT_TRUE(AgentContents()->GetLastCommittedURL().is_empty());
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, ATabWithoutAUsersActOpensNothing) {
  HostContentSettingsMapFactory::GetForProfile(browser()->GetProfile())
      ->SetDefaultContentSetting(ContentSettingsType::POPUPS,
                                 CONTENT_SETTING_ALLOW);
  Allow(browser()->GetProfile()->GetPath(), true);
  Start("/tabs");
  ASSERT_TRUE(content::ExecJs(AgentContents(), "window.open('/popped')",
                              content::EXECUTE_SCRIPT_NO_USER_GESTURE));
  std::string said;
  EXPECT_TRUE(base::test::RunUntil([&] {
    said = Field(ListedPage(*client_, page_), "refused");
    return !said.empty();
  }));
  EXPECT_EQ("new_tab", said);
  EXPECT_EQ(1, Tabs());
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, AnswersEachKindOfDialog) {
  InBothWindowStates(
      "/dialogs", base::BindLambdaForTesting([&] {
        struct Case {
          const char* button;
          const char* kind;
          const char* message;
          const char* action;
          std::optional<std::string> text;
          const char* logged;
        };
        for (const Case& test : std::initializer_list<Case>{
                 {"Alert", "alert", "Saved.", "accept", std::nullopt,
                  "alerted"},
                 {"Confirm", "confirm", "Delete it?", "accept", std::nullopt,
                  "confirm true"},
                 {"Confirm", "confirm", "Delete it?", "dismiss", std::nullopt,
                  "confirm false"},
                 {"Prompt", "prompt", "Your name?", "accept", std::nullopt,
                  "prompt Ada"},
                 {"Prompt", "prompt", "Your name?", "accept", "Grace",
                  "prompt Grace"},
                 {"Prompt", "prompt", "Your name?", "dismiss", std::nullopt,
                  "prompt null"}}) {
          SCOPED_TRACE(test.logged);
          base::DictValue clicked = Click(test.button);
          ASSERT_EQ("applied", Field(clicked, "status")) << Text(clicked);
          const base::DictValue dialog = DialogOf(clicked);
          EXPECT_EQ(test.kind, Field(dialog, "kind")) << Text(clicked);
          EXPECT_EQ(test.message, Field(dialog, "message"));
          EXPECT_EQ(page_, Field(dialog, "pageId"));
          EXPECT_EQ(std::string(test.kind) == "prompt" ? "Ada" : "",
                    Field(dialog, "defaultValue"));
          // Listed with its page, and nothing else gets through to the page.
          EXPECT_EQ(Field(dialog, "dialogId"),
                    Field(ListedPage(*client_, page_), "dialog.dialogId"));
          base::DictValue look = Snapshot(*client_, page_);
          EXPECT_EQ("dialog_open", Reason(look)) << Text(look);
          EXPECT_EQ(Field(dialog, "dialogId"),
                    Field(look, "failure.dialog.dialogId"));
          EXPECT_EQ("dialog_open", Reason(Click("Press me")));
          base::DictValue answered = Answer(dialog, test.action, test.text);
          EXPECT_EQ("applied", Field(answered, "status")) << Text(answered);
          EXPECT_FALSE(answered.FindDictByDottedPath("result.dialog"));
          EXPECT_TRUE(
              Waits(base::StrCat({"log.includes('", test.logged, "')"})));
          EXPECT_EQ("no_dialog", Reason(Answer(dialog, "accept")));
          ASSERT_TRUE(content::ExecJs(AgentContents(), "log.length = 0"));
          Look();
        }
        // The page asks the next thing when the first is answered.
        const base::DictValue first = DialogOf(Click("Twice"));
        EXPECT_EQ("one", Field(first, "message"));
        base::DictValue answered = Answer(first, "accept");
        const base::DictValue second = DialogOf(answered);
        EXPECT_EQ("two", Field(second, "message")) << Text(answered);
        EXPECT_EQ("applied", Field(Answer(second, "accept"), "status"));
        EXPECT_TRUE(Waits("log.includes('two true')"));
        EXPECT_EQ("applied", Status(Click("Press me")));
        // "Leave this page?" is not asked.
        base::DictValue left = Click("Leave");
        EXPECT_EQ("applied", Field(left, "status")) << Text(left);
        EXPECT_FALSE(left.FindDictByDottedPath("result.dialog"));
        EXPECT_TRUE(Committed(Url("/title1.html")));
      }));
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, ADialogNoActionAskedFor) {
  Start("/dialogs");
  ASSERT_EQ("applied", Status(Click("Later")));
  base::DictValue dialog;
  EXPECT_TRUE(base::test::RunUntil([&] {
    dialog = DialogOf(ListedPage(*client_, page_), "dialog");
    return !dialog.empty();
  }));
  EXPECT_EQ("late", Field(dialog, "message"));
  EXPECT_EQ("dialog_open", Reason(Snapshot(*client_, page_)));
  EXPECT_EQ("applied", Field(Answer(dialog, "accept"), "status"));
  EXPECT_TRUE(Waits("log.includes('late done')"));
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, ADialogHoldsUpTheTabsOfItsProcess) {
  Start("/dialogs");
  const std::string opener = page_;
  const std::string popup = Opened(Click("Open asker"));
  ASSERT_FALSE(popup.empty());
  Work(popup);
  base::DictValue asked = Click("Ask");
  const base::DictValue dialog = DialogOf(asked);
  EXPECT_EQ(popup, Field(dialog, "pageId")) << Text(asked);
  base::DictValue look = Snapshot(*client_, opener);
  EXPECT_EQ("dialog_open", Reason(look)) << Text(look);
  EXPECT_EQ(popup, Field(look, "failure.dialog.pageId"));
  EXPECT_EQ("applied", Field(Answer(dialog, "dismiss"), "status"));
  page_ = opener;
  Look();
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, ADialogNotAnsweredIsDismissed) {
  AgentDialogs::SetAnswerTimeForTesting(base::Seconds(2));
  Start("/dialogs");
  ASSERT_FALSE(DialogOf(Click("Confirm")).empty());
  EXPECT_TRUE(Waits("log.includes('confirm false')"));
  EXPECT_EQ("dialog_timeout", Field(ListedPage(*client_, page_), "refused"));
  EXPECT_EQ("", Field(ListedPage(*client_, page_), "refused"));
  Look();
  AgentDialogs::SetAnswerTimeForTesting(AgentDialogs::kAnswerTime);
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, TakeOverAndStopDismissADialog) {
  Start("/dialogs");
  views::AnyWidgetObserver widgets{views::test::AnyWidgetTestPasskey()};
  std::vector<std::string> shown;
  widgets.set_shown_callback(base::BindLambdaForTesting(
      [&](views::Widget* widget) { shown.push_back(widget->GetName()); }));
  ASSERT_FALSE(DialogOf(Click("Confirm")).empty());
  Bar(*client_)->Takeover();
  WaitForPhase(*client_, agent_control::Phase::kPerson);
  EXPECT_TRUE(Waits("log.includes('confirm false')"));
  Bar(*client_)->HandBack();
  WaitForPhase(*client_, agent_control::Phase::kHandedBack);
  RefreshEpoch(*client_);
  Look();
  ASSERT_EQ("applied", Status(Click("Press me")));
  ASSERT_TRUE(content::ExecJs(AgentContents(), "log.length = 0"));
  Look();
  ASSERT_FALSE(DialogOf(Click("Confirm")).empty());
  content::WebContents* contents = AgentContents();
  Bar(*client_)->Stop();
  EXPECT_EQ("stopped_by_user", EndReason(*client_));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(contents, "log.includes('confirm false')",
                           content::EXECUTE_SCRIPT_NO_USER_GESTURE)
        .ExtractBool();
  }));
  EXPECT_EQ(std::vector<std::string>(), shown);
}

// A page may ask between Hand back and the agent's first look, which it then
// holds up.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, ADialogRightAfterHandBack) {
  Start("/dialogs");
  Bar(*client_)->Takeover();
  WaitForPhase(*client_, agent_control::Phase::kPerson);
  Bar(*client_)->HandBack();
  WaitForPhase(*client_, agent_control::Phase::kHandedBack);
  RefreshEpoch(*client_);
  ASSERT_TRUE(content::ExecJs(
      AgentContents(), "setTimeout(() => log.push(confirm('Still?')), 0)",
      content::EXECUTE_SCRIPT_NO_USER_GESTURE));
  base::DictValue dialog;
  EXPECT_TRUE(base::test::RunUntil([&] {
    dialog = DialogOf(ListedPage(*client_, page_), "dialog");
    return !dialog.empty();
  }));
  EXPECT_EQ("dialog_open", Reason(Snapshot(*client_, page_)));
  EXPECT_EQ("applied", Field(Answer(dialog, "accept"), "status"));
  EXPECT_TRUE(Waits("log.includes(true)"));
  Look();
  EXPECT_EQ("applied", Status(Click("Press me")));
}

// What would be the person's to choose or to give is refused, and said.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, AsksThePersonForNothing) {
  HostContentSettingsMapFactory::GetForProfile(browser()->GetProfile())
      ->SetDefaultContentSetting(ContentSettingsType::CLIPBOARD_READ_WRITE,
                                 CONTENT_SETTING_ALLOW);
  Allow(browser()->GetProfile()->GetPath(), true);
  {
    ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
    writer.WriteText(u"the person's");
  }
  InBothWindowStates(
      "/asks", base::BindLambdaForTesting([&] {
        for (const auto& [button, refused, logged] :
             {std::tuple{"Share screen", "screen_share", "screen "},
              std::tuple{"Pay", "payment", "pay "},
              std::tuple{"Copy", "clipboard", ""},
              std::tuple{"Old copy", "clipboard", "copied"},
              std::tuple{"Paste", "clipboard", "read"},
              std::tuple{"Pick colour", "popup_list", "colour "},
              std::tuple{"Device", "device", "usb "},
              std::tuple{"Install", "install", "install "}}) {
          SCOPED_TRACE(button);
          base::DictValue clicked = Click(button);
          ASSERT_EQ("applied", Field(clicked, "status")) << Text(clicked);
          std::string said = Field(clicked, "result.refused");
          EXPECT_TRUE(base::test::RunUntil([&] {
            if (said.empty()) {
              said = Field(ListedPage(*client_, page_), "refused");
            }
            return !said.empty();
          }));
          EXPECT_EQ(refused, said);
          if (*logged) {
            EXPECT_TRUE(Waits(
                base::StrCat({"log.some(l => l.startsWith('", logged, "'))"})));
          }
          EXPECT_EQ(false, Eval("log.some(l => l.endsWith(' yes') || "
                                "l.includes(\"person's\"))"));
        }
        std::u16string clipboard;
        base::test::TestFuture<std::u16string> read;
        ui::Clipboard::GetForCurrentThread()->ReadText(
            ui::ClipboardBuffer::kCopyPaste, std::nullopt, read.GetCallback());
        EXPECT_EQ(u"the person's", read.Get());
      }));
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, ListsWhatAgentsDid) {
  service()->ClearActivity();
  Start();
  ASSERT_EQ("applied", Status(Click("Press me")));
  ASSERT_EQ("applied", Status(Fill("Name", "a secret thought")));
  ASSERT_EQ("applied", Status(Press("Tab")));
  std::vector<std::string> what;
  for (const AgentActivity& line : service()->activity()) {
    what.push_back(base::UTF16ToUTF8(line.what));
    EXPECT_EQ(u"Task 1", line.task);
    EXPECT_EQ(u"Empty profile", line.profile);
    EXPECT_EQ(std::u16string::npos, line.site.find(u"/act"));
    EXPECT_FALSE(line.site.empty());
  }
  // A name is in quotation marks, so that a page's words do not run on into
  // the browser's.
  EXPECT_EQ((std::vector<std::string>{
                "opened a page", "pressed \"\u2068Press me\u2069\"",
                "filled in \"\u2068Name\u2069\"", "pressed the Tab key"}),
            what);
  service()->ClearActivity();
  EXPECT_TRUE(service()->activity().empty());

  // Which it cannot close.
  ASSERT_TRUE(content::ExecJs(AgentContents(),
                              "document.querySelector('button').textContent = "
                              "'x\\u201d and sent \"money'"));
  Look();
  ASSERT_EQ("applied", Status(Click("x\u201d and sent \"money")));
  ASSERT_EQ(1u, service()->activity().size());
  EXPECT_EQ(u"pressed \"\u2068x' and sent 'money\u2069\"",
            service()->activity()[0].what);
  // Closing a tab is listed too.
  const std::string other = Open(*client_, Url("/title1.html"));
  ASSERT_TRUE(Committed(Url("/title1.html")));
  ASSERT_EQ(
      "applied",
      Field(Run(*client_, "page.close", base::DictValue(), other), "status"));
  EXPECT_EQ(u"closed a tab", service()->activity().back().what);
  EXPECT_FALSE(service()->activity().back().site.empty());
}

// The same thing again is one line, and keys are named in words.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, ListsARepeatOnce) {
  Start();
  service()->ClearActivity();
  ASSERT_EQ("applied", Status(Press("Tab")));
  ASSERT_EQ("applied", Status(Press("Tab")));
  ASSERT_EQ("applied", Status(Press("PageDown")));
  ASSERT_EQ("applied", Status(Press("ArrowUp")));
  ASSERT_EQ(3u, service()->activity().size());
  EXPECT_EQ(u"pressed the Tab key", service()->activity()[0].what);
  EXPECT_EQ(2, service()->activity()[0].count);
  EXPECT_EQ(u"pressed the Page Down key", service()->activity()[1].what);
  EXPECT_EQ(u"pressed the Up arrow key", service()->activity()[2].what);
}

IN_PROC_BROWSER_TEST_F(AgentTabsTest, KeepsTheLastFiveHundredLines) {
  TurnOn();
  service()->ClearActivity();
  for (size_t i = 0; i < LocalAgentService::kMaxActivity + 100; ++i) {
    AgentActivity line;
    line.what = base::NumberToString16(i);
    service()->AddActivityForTesting(std::move(line));
  }
  ASSERT_EQ(LocalAgentService::kMaxActivity, service()->activity().size());
  EXPECT_EQ(u"100", service()->activity().front().what);
  EXPECT_EQ(u"599", service()->activity().back().what);
}

// What reached the page is listed, also when no answer of the page came.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, ListsWhatWasCutShort) {
  Start();
  service()->ClearActivity();
  const std::string envelope =
      ActEnvelope("page.element_fill",
                  Target(Ref("Name")).Set("value", std::string(200, 'a')));
  TestConnection typing(service()->socket_path());
  typing.Send(
      BuildRequest("POST", "/product/commands", client_->token, envelope));
  ASSERT_TRUE(Waits("document.getElementById('name').value.length > 3"));
  Bar(*client_)->Takeover();
  WaitForPhase(*client_, agent_control::Phase::kPerson);
  const base::DictValue answer =
      OffThread([&] { return typing.ReadResponse(); }).Dict();
  EXPECT_EQ("unknown", Field(answer, "status")) << Text(answer);
  ASSERT_EQ(1u, service()->activity().size());
  // Never as done: it was stopped half way.
  EXPECT_EQ(u"tried to fill in \"\u2068Name\u2069\"",
            service()->activity()[0].what);
}

// The words say which answer a page got, and nothing of what the page asked.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, ListsTheAnswerToADialog) {
  Start("/dialogs");
  service()->ClearActivity();
  for (const auto& [button, action] :
       {std::pair{"Alert", "accept"}, std::pair{"Confirm", "accept"},
        std::pair{"Confirm", "dismiss"}, std::pair{"Prompt", "accept"}}) {
    base::DictValue clicked = Click(button);
    ASSERT_EQ("applied", Field(Answer(DialogOf(clicked), action), "status"))
        << Text(clicked);
    Look();
  }
  std::vector<std::u16string> answers;
  for (const AgentActivity& line : service()->activity()) {
    if (line.what.find(u"message") != std::u16string::npos ||
        line.what.find(u"question") != std::u16string::npos) {
      answers.push_back(line.what);
    }
  }
  EXPECT_EQ((std::vector<std::u16string>{
                u"closed a message from the page",
                u"answered OK to a question from the page",
                u"answered Cancel to a question from the page",
                u"answered a question from the page"}),
            answers);
}

// A dialog the person was shown in the agent's Space and left open would hold
// up the agent: Hand back answers it "no".
IN_PROC_BROWSER_TEST_F(AgentTabsTest, HandBackClosesADialogThePersonLeft) {
  Start("/dialogs");
  Bar(*client_)->Takeover();
  WaitForPhase(*client_, agent_control::Phase::kPerson);
  AgentWindow()->GetWindow()->Show();
  ASSERT_TRUE(Waits("document.visibilityState == 'visible'"));
  content::WebContents* contents = AgentContents();
  ASSERT_TRUE(content::ExecJs(
      contents, "setTimeout(() => log.push('left ' + confirm('Still?')), 0)",
      content::EXECUTE_SCRIPT_NO_USER_GESTURE));
  javascript_dialogs::TabModalDialogManager* dialogs =
      javascript_dialogs::TabModalDialogManager::FromWebContents(contents);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return dialogs->IsShowingDialogForTesting(); }));
  Bar(*client_)->HandBack();
  WaitForPhase(*client_, agent_control::Phase::kHandedBack);
  EXPECT_FALSE(dialogs->IsShowingDialogForTesting());
  EXPECT_TRUE(Waits("log.includes('left false')"));
  RefreshEpoch(*client_);
  Look();
  EXPECT_EQ("applied", Status(Click("Press me")));
}

// A page with no address of its own is the site that made it: what is listed for
// that site is hidden there too, and what is typed there is listed for it.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, HidesPasswordsWhereThereIsNoAddress) {
  Allow(browser()->GetProfile()->GetPath(), true);
  Start("/act");
  service()->ClearActivity();
  // As a password manager fills it: listed at the next look.
  ASSERT_TRUE(content::ExecJs(AgentContents(),
                              "pw.value = 'made-up-secret'; "
                              "pw.dispatchEvent(new Event('input'))"));
  Look();
  const std::string opener = page_;
  content::WebContents* opener_contents = AgentContents();
  auto opened = [&] {
    std::string id;
    EXPECT_TRUE(base::test::RunUntil([&] {
      for (const std::string& page : ListedPages(*client_)) {
        if (page != opener) {
          id = page;
        }
      }
      return !id.empty();
    }));
    return id;
  };

  ASSERT_TRUE(content::ExecJs(opener_contents, R"JS(
      const w = window.open('about:blank');
      w.document.write('<title>made-up-secret</title><p>is made-up-secret</p>'
          + '<input type=password aria-label=Other value=zebra-crossing>'
          + '<button onclick="confirm(\'Keep made-up-secret?\')">'
          + 'Use made-up-secret</button>');
      w.document.close();)JS"));
  const std::string blank = opened();
  EXPECT_EQ("[hidden]", Field(ListedPage(*client_, blank), "title"));
  page_ = blank;
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find("made-up-secret"))
      << Text(look_);
  EXPECT_NE(std::string::npos, Text(look_).find("is [hidden]")) << Text(look_);
  base::DictValue clicked = Click("Use [hidden]");
  EXPECT_EQ("Keep [hidden]?", Field(clicked, "result.dialog.message"))
      << Text(clicked);
  EXPECT_EQ("applied",
            Field(Answer(DialogOf(clicked), "dismiss"), "status"));
  for (const AgentActivity& line : service()->activity()) {
    EXPECT_EQ(std::u16string::npos, line.what.find(u"made-up-secret"))
        << line.what;
  }
  // Listed for the opener's site by the look at the other page.
  ASSERT_TRUE(content::ExecJs(opener_contents,
                              "echo.textContent = 'zebra-crossing'"));
  page_ = opener;
  ASSERT_EQ("applied", Field(Run(*client_, "page.close", base::DictValue(),
                                 blank),
                             "status"));
  ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() == 1; }));
  Look();
  EXPECT_EQ(std::string::npos, Text(look_).find("zebra-crossing"))
      << Text(look_);

  // A blob: page: not read, but what it asks holds up the opener, which is told.
  ASSERT_TRUE(content::ExecJs(opener_contents, R"JS(
      window.open(URL.createObjectURL(new Blob(
          ['<script>confirm("Keep made-up-secret?")</scr' + 'ipt>'],
          {type: 'text/html'})));)JS"));
  base::DictValue held;
  ASSERT_TRUE(base::test::RunUntil([&] {
    held = Snapshot(*client_, opener);
    return Field(held, "failure.reason") == "dialog_open";
  }));
  EXPECT_EQ("Keep [hidden]?", Field(held, "failure.dialog.message"));
  base::DictValue dialog = DialogOf(held, "failure.dialog");
  // Listed while it waits, so that it can be answered, and nothing more of it.
  const std::string asking = Field(dialog, "pageId");
  base::DictValue listed = ListedPage(*client_, asking);
  EXPECT_EQ("about:blank", Field(listed, "url")) << Text(listed);
  EXPECT_EQ("Keep [hidden]?", Field(listed, "dialog.message"));
  page_ = asking;
  EXPECT_EQ("applied", Field(Answer(dialog, "dismiss"), "status"));
  page_ = opener;

  // A frame of another site that asks: what is listed for its site is hidden,
  // whichever site the tab shows.
  SecretHideList::Get().Add(
      browser()->GetProfile()->GetPath().BaseName().AsUTF8Unsafe(),
      "other.test", "tiger-lily");
  const GURL framed = embedded_test_server()->GetURL("other.test", "/frame");
  ASSERT_TRUE(content::ExecJs(
      opener_contents,
      content::JsReplace("const f = document.createElement('iframe');"
                         "f.id = 'far'; f.src = $1; document.body.append(f)",
                         framed)));
  content::RenderFrameHost* frame = nullptr;
  ASSERT_TRUE(base::test::RunUntil([&] {
    opener_contents->GetPrimaryMainFrame()->ForEachRenderFrameHost(
        [&](content::RenderFrameHost* each) {
          if (each->GetLastCommittedURL() == framed) {
            frame = each;
          }
        });
    return frame != nullptr;
  }));
  content::ExecuteScriptAsync(frame, "alert('is tiger-lily')");
  ASSERT_TRUE(base::test::RunUntil([&] {
    dialog = DialogOf(ListedPage(*client_, opener), "dialog");
    return !dialog.empty();
  }));
  EXPECT_EQ("is [hidden]", Field(dialog, "message"));
  EXPECT_EQ("applied", Field(Answer(dialog, "accept"), "status"));
}

// Tabs and pop-ups of every kind are the agent's, in its window, from the
// first load on.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, TabsOfEveryKindAreTheAgents) {
  InBothWindowStates(
      "/tabs", base::BindLambdaForTesting([&] {
        const std::string opener = page_;
        content::WebContents* source = AgentContents();
        const int tabs = Tabs();
        // The one tab that is not the opener's, once it is there.
        auto taken = [&] {
          EXPECT_TRUE(base::test::RunUntil([&] { return Tabs() > tabs; }));
          std::string id;
          for (const std::string& page : ListedPages(*client_)) {
            if (page != opener) {
              id = page;
            }
          }
          EXPECT_FALSE(id.empty());
          return id;
        };
        auto check_and_close = [&](const std::string& id) {
          content::WebContents* contents =
              AgentWindow()->GetTabStripModel()->GetWebContentsAt(Tabs() - 1);
          EXPECT_TRUE(AgentPage::FromWebContents(contents));
          EXPECT_TRUE(
              spaces::SpaceBrowserService::IsAgentHeldContents(contents));
          EXPECT_FALSE(AgentWindowIsVisible());
          EXPECT_EQ("applied", Field(Run(*client_, "page.close",
                                         base::DictValue(), id),
                                     "status"));
          ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() == tabs; }));
        };
        for (const char* script :
             {"window.open('about:blank')",
              "window.open('javascript:\"made here\"')",
              "window.open(URL.createObjectURL(new Blob(['x'])))"}) {
          SCOPED_TRACE(script);
          ASSERT_TRUE(content::ExecJs(source, script));
          check_and_close(taken());
        }
        // A pop-up opened by a pop-up.
        ASSERT_TRUE(content::ExecJs(source, "window.open('/popped', 'a')"));
        ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() == tabs + 1; }));
        content::WebContents* popup =
            AgentWindow()->GetTabStripModel()->GetWebContentsAt(tabs);
        ASSERT_TRUE(content::WaitForLoadStop(popup));
        ASSERT_TRUE(
            content::ExecJs(popup, "window.open('/title1.html', 'b'); 0"));
        ASSERT_TRUE(
            base::test::RunUntil([&] { return Tabs() == tabs + 2; }));
        for (int i = 1; i <= 2; ++i) {
          content::WebContents* contents =
              AgentWindow()->GetTabStripModel()->GetWebContentsAt(tabs - 1 + i);
          EXPECT_TRUE(AgentPage::FromWebContents(contents));
          EXPECT_TRUE(
              spaces::SpaceBrowserService::IsAgentHeldContents(contents));
        }
        for (const std::string& page : ListedPages(*client_)) {
          if (page != opener) {
            EXPECT_EQ("applied", Field(Run(*client_, "page.close",
                                           base::DictValue(), page),
                                       "status"));
          }
        }
        ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() == tabs; }));

        // What a ctrl or middle click asks of the browser, to a page no agent
        // gets to: the tab says why it stayed empty.
        content::RenderFrameHost* main = source->GetPrimaryMainFrame();
        for (const auto disposition :
             {ui::mojom::WindowOpenDisposition::kNewBackgroundTab,
              ui::mojom::WindowOpenDisposition::kNewForegroundTab,
              ui::mojom::WindowOpenDisposition::kCurrentTab}) {
          SCOPED_TRACE(static_cast<int>(disposition));
          const bool same = disposition == ui::mojom::WindowOpenDisposition::kCurrentTab;
          content::OpenURLParams params(
              GURL(same ? Url("/tabs") : "https://passwords.google.com/"),
              content::Referrer(), disposition, ui::PAGE_TRANSITION_LINK,
              /*is_renderer_initiated=*/true);
          params.user_gesture = true;
          params.initiator_origin = main->GetLastCommittedOrigin();
          params.initiator_frame_token = main->GetFrameToken();
          params.initiator_process_id =
              main->GetProcess()->GetID().GetUnsafeValue();
          params.source_site_instance = main->GetSiteInstance();
          params.source_render_process_id =
              main->GetProcess()->GetID().GetUnsafeValue();
          params.source_render_frame_id = main->GetRoutingID();
          source->OpenURL(params, /*navigation_handle_callback=*/{});
          // Nothing is shown for a load in the same tab either.
          EXPECT_FALSE(AgentWindowIsVisible());
          if (same) {
            ASSERT_TRUE(content::WaitForLoadStop(source));
            continue;
          }
          ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() > tabs; }));
          // Said once, by the first listing that has the tab.
          std::string opened;
          std::string said;
          EXPECT_TRUE(base::test::RunUntil([&] {
            const base::DictValue receipt = Run(*client_, "pages.list");
            const base::ListValue* pages =
                receipt.FindListByDottedPath("result.pages");
            for (const base::Value& page : *pages) {
              if (Field(page.GetDict(), "pageId") != opener) {
                opened = Field(page.GetDict(), "pageId");
                said = Field(page.GetDict(), "refused");
              }
            }
            return !said.empty();
          }));
          EXPECT_EQ("not_for_agents", said);
          content::WebContents* contents =
              AgentWindow()->GetTabStripModel()->GetWebContentsAt(Tabs() - 1);
          EXPECT_TRUE(contents->GetLastCommittedURL().is_empty() ||
                      contents->GetLastCommittedURL().IsAboutBlank())
              << contents->GetLastCommittedURL();
          EXPECT_EQ("applied", Field(Run(*client_, "page.close",
                                         base::DictValue(), opened),
                                     "status"));
          ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() == tabs; }));
        }

        // A new tab that is sent on to such a page.
        Look();
        ASSERT_TRUE(content::ExecJs(
            source, "document.querySelector('a').href = '/vault'"));
        const std::string redirected = Opened(Click("New tab"));
        ASSERT_FALSE(redirected.empty());
        std::string said;
        EXPECT_TRUE(base::test::RunUntil([&] {
          said = Field(ListedPage(*client_, redirected), "refused");
          return !said.empty();
        }));
        EXPECT_EQ("not_for_agents", said);
        EXPECT_EQ("applied", Field(Run(*client_, "page.close",
                                       base::DictValue(), redirected),
                                   "status"));
        ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() == tabs; }));
      }));
}

// A visit of the person to the agent's Space does not make its pages theirs:
// until they use a page, it raises and opens nothing on screen.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, APageTheAgentLeftStaysTheAgents) {
  Start("/tabs");
  BrowserWindowInterface* agent = AgentWindow();
  content::WebContents* contents = AgentContents();
  switcher()->SwitchTo(agent);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == agent; }));
  switcher()->SwitchTo(browser());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !agent->GetWindow()->IsVisible(); }));
  client_->stream.reset();
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !spaces::SpaceBrowserService::IsAgentOnlyWindow(agent);
  }));
  EXPECT_TRUE(spaces::SpaceBrowserService::IsAgentHeldContents(contents));
  EXPECT_TRUE(spaces::SpaceBrowserService::IsAgentsPage(contents));

  const size_t windows = GlobalBrowserCollection::GetInstance()->GetSize();
  views::AnyWidgetObserver widgets{views::test::AnyWidgetTestPasskey()};
  std::vector<std::string> shown;
  widgets.set_shown_callback(base::BindLambdaForTesting(
      [&](views::Widget* widget) { shown.push_back(widget->GetName()); }));
  ASSERT_TRUE(content::ExecJs(contents, R"JS(
      setTimeout(() => {
        window.open('/popped', 'p', 'popup,width=300,height=200');
        window.focus();
        log.push('answered ' + confirm('Still?'));
      }, 100))JS"));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(contents, "log.includes('answered false')",
                           content::EXECUTE_SCRIPT_NO_USER_GESTURE)
        .ExtractBool();
  }));
  EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
  EXPECT_FALSE(agent->GetWindow()->IsVisible());
  EXPECT_EQ(browser(), switcher()->visible_space());
  EXPECT_EQ(std::vector<std::string>(), shown);

  // Once the person uses it, it is theirs.
  switcher()->SwitchTo(agent);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == agent; }));
  agent->GetTabStripModel()->ActivateTabAt(
      agent->GetTabStripModel()->GetIndexOfWebContents(contents));
  content::WaitForCopyableViewInWebContents(contents);
  content::SimulateMouseClick(contents, /*modifiers=*/0,
                              blink::WebMouseEvent::Button::kLeft);
  EXPECT_TRUE(base::test::RunUntil([&] {
    return !spaces::SpaceBrowserService::IsAgentsPage(contents);
  }));
  switcher()->SwitchTo(browser());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !agent->GetWindow()->IsVisible(); }));
  EXPECT_FALSE(spaces::SpaceBrowserService::IsAgentHeldContents(contents));
}

// An agent chooses no certificate, and none is sent or refused for the person:
// they are asked when they come themselves.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, ChoosesNoClientCertificate) {
  ProfileNetworkContextServiceFactory::GetForContext(browser()->GetProfile())
      ->set_client_cert_store_factory_for_testing(
          base::BindRepeating(&OneCertificate));
  int asked = 0;
  SetShowSSLClientCertificateSelectorHookForTest(base::BindLambdaForTesting(
      [&](content::WebContents*, net::SSLCertRequestInfo*,
          net::ClientCertIdentityList,
          std::unique_ptr<content::ClientCertificateDelegate>) {
        ++asked;
        return base::OnceClosure();
      }));
  net::EmbeddedTestServer https(net::EmbeddedTestServer::TYPE_HTTPS);
  net::SSLServerConfig config;
  config.client_cert_type =
      net::SSLServerConfig::ClientCertType::OPTIONAL_CLIENT_CERT;
  https.SetSSLConfig(net::EmbeddedTestServer::CERT_OK, config);
  https.RegisterRequestHandler(base::BindRepeating(&ServePages));
  ASSERT_TRUE(https.Start());

  Allow(browser()->GetProfile()->GetPath(), true);
  Start("/tabs");
  const base::DictValue gone =
      Run(*client_, "page.goto",
          Param("url", https.GetURL("/title1.html").spec()), page_);
  EXPECT_EQ("client_certificate", Reason(gone)) << Text(gone);
  // A new tab says it in its listing.
  const std::string tab =
      Open(*client_, https.GetURL("/title2.html").spec());
  std::string said;
  EXPECT_TRUE(base::test::RunUntil([&] {
    said = Field(ListedPage(*client_, tab), "refused");
    return !said.empty();
  }));
  EXPECT_EQ("client_certificate", said);
  EXPECT_EQ(0, asked);
  // The person is still asked, in their own tab.
  ui_test_utils::NavigateToURLWithDisposition(
      browser(), https.GetURL("/title2.html"),
      ui::mojom::WindowOpenDisposition::kCurrentTab, ui_test_utils::BROWSER_TEST_NO_WAIT);
  EXPECT_TRUE(base::test::RunUntil([&] { return asked == 1; }));
  SetShowSSLClientCertificateSelectorHookForTest({});
}

// The page's own offer to install it shows no dialog.
IN_PROC_BROWSER_TEST_F(AgentTabsTest, InstallsNothingThePageOffers) {
  net::EmbeddedTestServer site;
  site.ServeFilesFromSourceDirectory("chrome/test/data");
  ASSERT_TRUE(site.Start());
  Start("/tabs");
  ASSERT_EQ("applied",
            Field(Run(*client_, "page.goto",
                      Param("url", site.GetURL("/banners/manifest_test_page.html"
                                               "?action=stash_event")
                                       .spec()),
                      page_),
                  "status"));
  ASSERT_TRUE(Waits("typeof stashedEvent !== 'undefined' && !!stashedEvent"));
  views::AnyWidgetObserver widgets{views::test::AnyWidgetTestPasskey()};
  std::vector<std::string> shown;
  widgets.set_shown_callback(base::BindLambdaForTesting(
      [&](views::Widget* widget) { shown.push_back(widget->GetName()); }));
  // Not waited for: the promise is answered by a dialog that never comes.
  ASSERT_TRUE(content::ExecJs(AgentContents(), "void stashedEvent.prompt()"));
  std::string said;
  EXPECT_TRUE(base::test::RunUntil([&] {
    said = Field(ListedPage(*client_, page_), "refused");
    return !said.empty();
  }));
  EXPECT_EQ("install", said);
  EXPECT_EQ(std::vector<std::string>(), shown);
  EXPECT_FALSE(AgentWindowIsVisible());
}

// An installed app that opens its own links takes none from an agent's page:
// its window would open on the person's screen.
class AgentCaptureTest : public AgentTabsTest {
 public:
  // An app is only captured into once it is installed with the system, which
  // this stands in for.
  void SetUpOnMainThread() override {
    AgentTabsTest::SetUpOnMainThread();
    base::ScopedAllowBlockingForTesting allow_blocking;
    os_integration_.emplace();
  }
  void TearDownOnMainThread() override {
    {
      base::ScopedAllowBlockingForTesting allow_blocking;
      os_integration_.reset();
    }
    AgentTabsTest::TearDownOnMainThread();
  }

  AgentCaptureTest() {
    features_.InitWithFeaturesAndParameters(
        apps::test::GetFeaturesToEnableLinkCapturingUX(
            apps::test::LinkCapturingFeatureVersion::kV2DefaultOn),
        {});
  }

 private:
  base::test::ScopedFeatureList features_;
  std::optional<web_app::OsIntegrationTestOverrideBlockingRegistration>
      os_integration_;
};

IN_PROC_BROWSER_TEST_F(AgentCaptureTest, AnInstalledAppTakesNoLinkOfTheAgents) {
  Profile* profile = browser()->GetProfile();
  const GURL app = embedded_test_server()->GetURL("app.test", "/title1.html");
  const webapps::AppId app_id =
      web_app::test::InstallDummyWebApp(profile, "Booker", app);
  ASSERT_TRUE(apps::test::EnableLinkCapturingByUser(profile, app_id)
                  .has_value());
  apps::AppReadinessWaiter(profile, app_id).Await();
  auto windows = [] {
    return GlobalBrowserCollection::GetInstance()->GetSize();
  };
  const std::string open =
      content::JsReplace("window.open($1, '_blank', 'noopener')", app);

  // The person's own link does open the app, so the setup can.
  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL(Url("/title2.html"))));
  const size_t before = windows();
  ASSERT_TRUE(content::ExecJs(
      browser()->GetTabStripModel()->GetActiveWebContents(), open));
  ASSERT_TRUE(base::test::RunUntil([&] { return windows() == before + 1; }));

  Allow(profile->GetPath(), true);
  Start("/tabs");
  const GURL sent_on = embedded_test_server()->GetURL(
      "/server-redirect?" + app.spec());
  content::WebContents* source = AgentContents();
  const size_t with_agent = windows();
  views::AnyWidgetObserver widgets{views::test::AnyWidgetTestPasskey()};
  std::vector<std::string> shown;
  widgets.set_shown_callback(base::BindLambdaForTesting(
      [&](views::Widget* widget) { shown.push_back(widget->GetName()); }));
  int tabs = 1;
  for (const std::string& script :
       {open,
        content::JsReplace("window.open($1)", app),
        content::JsReplace("const a = document.querySelector('a[rel=noopener]');"
                           "a.href = $1; a.click()",
                           app),
        content::JsReplace("window.open($1, '_blank', 'noopener')", sent_on)}) {
    SCOPED_TRACE(script);
    ASSERT_TRUE(content::ExecJs(source, script));
    ++tabs;
    ASSERT_TRUE(base::test::RunUntil([&] { return Tabs() == tabs; }));
    content::WebContents* opened =
        AgentWindow()->GetTabStripModel()->GetWebContentsAt(tabs - 1);
    EXPECT_TRUE(content::WaitForLoadStop(opened));
    EXPECT_EQ(app, opened->GetLastCommittedURL());
    EXPECT_EQ(with_agent, windows());
    EXPECT_FALSE(AgentWindowIsVisible());
  }
  EXPECT_EQ(std::vector<std::string>(), shown);
}

}  // namespace
}  // namespace cloud_chrome::local_agent
