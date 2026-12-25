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
#include "chrome/browser/chrome_content_browser_client.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_browsertest_base.h"
#include "chrome/common/cloud_chrome/agent_actions.mojom.h"
#include "components/javascript_dialogs/app_modal_dialog_manager.h"
#include "content/public/browser/javascript_dialog_manager.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/common/content_client.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_provider.h"
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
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

  base::DictValue opened = Click("New tab");
  EXPECT_EQ("new_tab", Field(opened, "result.refused")) << Text(opened);
  EXPECT_EQ(Url("/title1.html"), Field(opened, "result.refusedUrl"));
  EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
  EXPECT_EQ(1, AgentWindow()->GetTabStripModel()->count());

  base::DictValue vault = Click("Vault");
  EXPECT_EQ("not_for_agents", Field(vault, "result.refused")) << Text(vault);
  EXPECT_EQ(Url("/act"), AgentContents()->GetLastCommittedURL().spec());

  // Answered "no", with nothing on screen and the page not held up.
  base::DictValue asked = Click("Delete");
  EXPECT_EQ("dialog", Field(asked, "result.refused")) << Text(asked);
  EXPECT_TRUE(Waits("log.includes('answer false')"));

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

IN_PROC_BROWSER_TEST_F(AgentActionsTest, WatchingDoesNotLetItOpenWindows) {
  Start("/states");
  AgentWindow()->GetWindow()->ShowInactive();
  ASSERT_TRUE(Waits("document.visibilityState == 'visible'"));
  const size_t windows = GlobalBrowserCollection::GetInstance()->GetSize();
  const int tabs = AgentWindow()->GetTabStripModel()->count();
  base::DictValue opened = Click("Booking");
  EXPECT_EQ("new_tab", Field(opened, "result.refused")) << Text(opened);
  EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
  EXPECT_EQ(tabs, AgentWindow()->GetTabStripModel()->count());
}

IN_PROC_BROWSER_TEST_F(AgentActionsTest, KeepsRefusalsForTheNextLook) {
  Start("/states");
  // After the click was answered.
  ASSERT_EQ("applied", Status(Click("Later")));
  base::PlatformThread::Sleep(base::Milliseconds(800));
  Look();
  EXPECT_EQ("new_tab", Field(look_, "result.page.refused")) << Text(look_);
  EXPECT_EQ(Url("/title1.html"), Field(look_, "result.page.refusedUrl"));
  Look();
  EXPECT_FALSE(look_.FindStringByDottedPath("result.page.refused"));
  // And what a page opened by the agent ran into.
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

// Lets a window that is not on screen open others, which the browser refuses,
// to see what that would do.
class OpeningBrowserClient : public ChromeContentBrowserClient {
 public:
  bool CanCreateWindow(
      content::RenderFrameHost* opener,
      const GURL& opener_url,
      const GURL& opener_top_level_frame_url,
      const url::Origin& source_origin,
      content::mojom::WindowContainerType container_type,
      const GURL& target_url,
      const content::Referrer& referrer,
      const std::string& frame_name,
      WindowOpenDisposition disposition,
      const blink::mojom::WindowFeatures& features,
      bool user_gesture,
      bool opener_suppressed,
      bool* no_javascript_access) override {
    *no_javascript_access = false;
    return true;
  }
};

IN_PROC_BROWSER_TEST_F(AgentActionsTest, NewTabFromAnUnseenWindow) {
  Start();
  OpeningBrowserClient client;
  content::ContentBrowserClient* before =
      content::SetBrowserClientForTesting(&client);
  for (const char* window : {"never shown", "shown and hidden"}) {
    if (std::string(window) != "never shown") {
      ShowAndHide();
      ASSERT_TRUE(ui_test_utils::NavigateToURL(AgentWindow(),
                                               GURL(Url("/act"))));
      Look();
    }
    const size_t windows = GlobalBrowserCollection::GetInstance()->GetSize();
    const int tabs = AgentWindow()->GetTabStripModel()->count();
    EXPECT_EQ("applied", Status(Click("New tab")));
    ASSERT_TRUE(base::test::RunUntil([&] {
      return AgentWindow()->GetTabStripModel()->count() > tabs ||
             GlobalBrowserCollection::GetInstance()->GetSize() > windows;
    }));
    content::WebContents* opened =
        AgentWindow()->GetTabStripModel()->GetActiveWebContents();
    // What step 0 found, and the design is built on: a tab in the same window,
    // which becomes visible, and no opener for a target=_blank link.
    EXPECT_GT(AgentWindow()->GetTabStripModel()->count(), tabs) << window;
    EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
    EXPECT_TRUE(AgentWindowIsVisible()) << window;
    EXPECT_FALSE(opened->HasOpener()) << window;
    LOG(INFO) << "STEP0|new tab|" << window << "|same window "
              << (AgentWindow()->GetTabStripModel()->count() > tabs)
              << "|window visible " << AgentWindowIsVisible() << "|active "
              << AgentWindow()->GetWindow()->IsActive() << "|opener "
              << opened->HasOpener();
    AgentWindow()->GetTabStripModel()->ActivateTabAt(0);
    // A window a script opens, as a sign-in popup is.
    const int before_popup = AgentWindow()->GetTabStripModel()->count();
    Look();
    EXPECT_EQ("applied", Status(Click("Pop up")));
    ASSERT_TRUE(base::test::RunUntil([&] {
      return AgentWindow()->GetTabStripModel()->count() > before_popup ||
             GlobalBrowserCollection::GetInstance()->GetSize() > windows;
    }));
    EXPECT_GT(AgentWindow()->GetTabStripModel()->count(), before_popup);
    EXPECT_EQ(windows, GlobalBrowserCollection::GetInstance()->GetSize());
    EXPECT_TRUE(AgentWindow()
                    ->GetTabStripModel()
                    ->GetActiveWebContents()
                    ->HasOpener())
        << window;
    LOG(INFO) << "STEP0|window.open|" << window << "|same window "
              << (AgentWindow()->GetTabStripModel()->count() > before_popup)
              << "|new window "
              << (GlobalBrowserCollection::GetInstance()->GetSize() > windows)
              << "|window visible " << AgentWindowIsVisible() << "|opener "
              << AgentWindow()
                     ->GetTabStripModel()
                     ->GetActiveWebContents()
                     ->HasOpener();
    AgentWindow()->GetTabStripModel()->ActivateTabAt(0);
  }
  content::SetBrowserClientForTesting(before);
}

// Keeps a dialog open and answers it later, as the `dialog` command will.
class HeldDialogs : public content::JavaScriptDialogManager,
                    public content::WebContentsDelegate {
 public:
  content::JavaScriptDialogManager* GetJavaScriptDialogManager(
      content::WebContents*) override {
    return this;
  }
  void RunJavaScriptDialog(content::WebContents*,
                           content::RenderFrameHost*,
                           content::JavaScriptDialogType,
                           const std::u16string& message,
                           const std::u16string&,
                           DialogClosedCallback callback,
                           bool* suppressed) override {
    *suppressed = false;
    message_ = message;
    callback_ = std::move(callback);
  }
  void RunBeforeUnloadDialog(content::WebContents*,
                             content::RenderFrameHost*,
                             bool,
                             DialogClosedCallback callback) override {
    std::move(callback).Run(true, std::u16string());
  }
  bool HandleJavaScriptDialog(content::WebContents*,
                              bool,
                              const std::u16string*) override {
    return false;
  }
  void CancelDialogs(content::WebContents*, bool) override {}

  std::u16string message_;
  DialogClosedCallback callback_;
};

IN_PROC_BROWSER_TEST_F(AgentActionsTest, ConfirmCanBeAnsweredLater) {
  Start();
  const std::string confirm = Ref("Delete");
  for (const char* window : {"never shown", "shown and hidden"}) {
    if (std::string(window) != "never shown") {
      ShowAndHide();
    }
    HeldDialogs dialogs;
    content::WebContents* contents = AgentContents();
    content::WebContentsDelegate* before = contents->GetDelegate();
    contents->SetDelegate(&dialogs);
    const std::string envelope =
        ActEnvelope("page.element_click", Target(confirm));
    TestConnection click(service()->socket_path());
    click.Send(BuildRequest("POST", "/product/commands", client_->token,
                            envelope));
    ASSERT_TRUE(base::test::RunUntil([&] { return !!dialogs.callback_; }));
    EXPECT_EQ(u"Delete?", dialogs.message_);
    // The page waits, and so does the answer to the click.
    base::PlatformThread::Sleep(base::Milliseconds(500));
    std::move(dialogs.callback_).Run(true, std::u16string());
    const base::DictValue answer =
        OffThread([&] { return click.ReadResponse(); }).Dict();
    EXPECT_EQ("applied", Field(answer, "status")) << Text(answer);
    EXPECT_TRUE(Waits("log.includes('answer true')"));
    ASSERT_TRUE(content::ExecJs(contents, "log.length = 0"));
    contents->SetDelegate(before);
    LOG(INFO) << "STEP0|confirm|" << window << "|answered later";
  }
}

}  // namespace
}  // namespace cloud_chrome::local_agent
