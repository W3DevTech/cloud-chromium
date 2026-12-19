// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/run_loop.h"
#include "base/test/bind.h"
#include "base/test/run_until.h"
#include "base/time/time.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_client.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_service.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/cloud_chrome/agent_control_overlay_view.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/blink/public/common/input/web_mouse_event.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/button/button_controller.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/label.h"
#include "url/gurl.h"

namespace cloud_chrome::agent_control {
namespace {

using ::cloud_chrome::views::AgentControlOverlayView;

class FakeBackend : public AgentControlBackend {
 public:
  void RequestTakeover() override { calls.push_back("takeover"); }
  void RequestHandBack() override { calls.push_back("handback"); }
  void RequestStop() override { calls.push_back("stop"); }
  void ReportWindow(bool watching, bool reduced_motion) override {
    reports.push_back({watching, reduced_motion});
  }
  void ReportPresented(const std::string& action_id) override {
    presented.push_back(action_id);
  }

  std::vector<std::string> calls;
  std::vector<std::pair<bool, bool>> reports;
  std::vector<std::string> presented;
};

ControlView MakeView(uint64_t sequence, Phase phase) {
  ControlView view;
  view.space_id = "space-agent-control";
  view.sequence = sequence;
  view.phase = phase;
  view.lease_epoch = 3;
  view.runtime_generation = 1;
  view.task_name = u"Book the 9am train";
  return view;
}

ControlView WithClick(ControlView view, const std::string& id, double x,
                      double y) {
  AgentAction action;
  action.action_id = id;
  action.kind = ActionKind::kClick;
  action.label = u"Clicking Continue";
  action.position = ActionPosition{x, y, 800.0, 600.0};
  action.started_at_ms = 1000;
  view.action = action;
  return view;
}

constexpr char kPage[] =
    "data:text/html,<title>Agent page</title>"
    "<body style='margin:0;background:white'>"
    "<button id=b style='position:fixed;left:40px;top:40px;width:120px;"
    "height:40px'>Continue</button>"
    "<input id=i style='position:fixed;left:40px;top:120px'>";

// The person presses Ctrl+Shift+. in `browser`'s window: a key event down the
// window's real event path (pre-target handlers, then the page), as the system
// would deliver it.
void PressTakeOverShortcut(BrowserWindowInterface* browser) {
  auto* native_window =
      static_cast<aura::Window*>(browser->GetWindow()->GetNativeWindow());
  aura::WindowTreeHost* host = native_window->GetHost();
  const int flags = ui::EF_CONTROL_DOWN | ui::EF_SHIFT_DOWN;
  ui::KeyEvent press(ui::EventType::kKeyPressed, ui::VKEY_OEM_PERIOD,
                     ui::DomCode::PERIOD, flags);
  std::ignore = host->GetEventSink()->OnEventFromSource(&press);
  ui::KeyEvent release(ui::EventType::kKeyReleased, ui::VKEY_OEM_PERIOD,
                       ui::DomCode::PERIOD, flags);
  std::ignore = host->GetEventSink()->OnEventFromSource(&release);
}

}  // namespace

class AgentControlBrowserTest : public InProcessBrowserTest {
 public:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }

  AgentControlService* control() {
    return g_browser_process->GetFeatures()
        ->space_browser_service()
        ->agent_control();
  }

  BrowserWindowInterface* window(BrowserWindowInterface* browser) {
    return browser;
  }

  // Adopts a session with a fake backend and shows it in `browser`'s window.
  AgentControlSession* Adopt(BrowserWindowInterface* browser, FakeBackend** backend) {
    auto session = std::make_unique<AgentControlSession>("space-agent-control");
    auto fake = std::make_unique<FakeBackend>();
    *backend = fake.get();
    session->SetBackend(std::move(fake));
    AgentControlSession* raw = control()->AdoptSession(std::move(session));
    control()->AttachWindow(window(browser), "space-agent-control");
    return raw;
  }

  AgentControlOverlayView* OverlayOf(BrowserWindowInterface* browser) {
    BrowserView* view = BrowserView::GetBrowserViewForBrowser(browser);
    for (::views::View* child : view->children()) {
      if (auto* overlay = ::views::AsViewClass<AgentControlOverlayView>(child)) {
        return overlay;
      }
    }
    return nullptr;
  }

  content::WebContents* Contents(BrowserWindowInterface* browser) {
    return browser->tab_strip_model()->GetActiveWebContents();
  }

  // A window that is not the front one may never produce a frame, so only the
  // windows whose pixels the test reads wait for one.
  void Load(BrowserWindowInterface* browser, bool wait_for_frame = true) {
    ASSERT_TRUE(ui_test_utils::NavigateToURL(browser, GURL(kPage)));
    if (wait_for_frame) {
      content::WaitForCopyableViewInWebContents(Contents(browser));
    }
  }
};

IN_PROC_BROWSER_TEST_F(AgentControlBrowserTest, GlowOnlyInTheSpacesWindow) {
  BrowserWindowInterface* other = CreateBrowser(browser()->GetProfile());
  Load(browser());
  Load(other, /*wait_for_frame=*/false);
  EXPECT_EQ(nullptr, OverlayOf(browser()));
  EXPECT_EQ(nullptr, OverlayOf(other));

  FakeBackend* backend = nullptr;
  AgentControlSession* session = Adopt(browser(), &backend);
  AgentControlOverlayView* overlay = OverlayOf(browser());
  ASSERT_NE(nullptr, overlay);
  EXPECT_EQ(nullptr, OverlayOf(other));

  // No agent yet: nothing is drawn.
  EXPECT_FALSE(overlay->GetVisible());
  session->ReceiveView(MakeView(1, Phase::kAgent), ViewSource::kPoll);
  EXPECT_TRUE(overlay->GetVisible());
  EXPECT_TRUE(overlay->glow()->glow_active());
  EXPECT_EQ(overlay->bounds(),
            BrowserView::GetBrowserViewForBrowser(browser())->GetLocalBounds());

  // The other window carries on as before: it takes script and input.
  EXPECT_EQ(nullptr, OverlayOf(other));
  ASSERT_TRUE(content::ExecJs(Contents(other),
                              "document.getElementById('i').value = 'hello';"));
  EXPECT_EQ("hello", content::EvalJs(Contents(other),
                                     "document.getElementById('i').value"));
  other->GetWindow()->Activate();

  // The glow goes when the agent is gone.
  session->ReceiveView(MakeView(2, Phase::kNone), ViewSource::kPoll);
  EXPECT_FALSE(overlay->glow()->glow_active());
  control()->StopWatching("space-agent-control");
  EXPECT_EQ(nullptr, OverlayOf(browser()));
}

IN_PROC_BROWSER_TEST_F(AgentControlBrowserTest, BarFollowsThePhases) {
  Load(browser());
  FakeBackend* backend = nullptr;
  AgentControlSession* session = Adopt(browser(), &backend);
  AgentControlOverlayView* overlay = OverlayOf(browser());
  ASSERT_NE(nullptr, overlay);

  session->ReceiveView(MakeView(1, Phase::kAgent), ViewSource::kPoll);
  auto* bar = overlay->bar();
  EXPECT_TRUE(bar->GetVisible());
  EXPECT_EQ(u"Agent is in control", bar->status_label()->GetText());
  EXPECT_NE(std::u16string::npos,
            bar->detail_label()->GetText().find(u"Book the 9am train"));
  EXPECT_EQ(u"Take over", bar->primary_button()->GetText());
  EXPECT_TRUE(bar->stop_button()->GetEnabled());

  // The person asked: the bar must not claim control yet.
  session->ReceiveView(MakeView(2, Phase::kTakeoverRequested),
                       ViewSource::kPoll);
  EXPECT_EQ(std::u16string::npos,
            bar->status_label()->GetText().find(u"You are in control"));

  ControlView in_flight = MakeView(3, Phase::kClickInFlight);
  in_flight.click_was_in_flight = true;
  session->ReceiveView(in_flight, ViewSource::kPoll);
  EXPECT_EQ(std::u16string::npos,
            bar->status_label()->GetText().find(u"You are in control"));

  ControlView person = MakeView(4, Phase::kPerson);
  person.click_was_in_flight = true;
  session->ReceiveView(person, ViewSource::kPoll);
  EXPECT_NE(std::u16string::npos,
            bar->status_label()->GetText().find(u"You are in control"));
  EXPECT_EQ(u"Hand back", bar->primary_button()->GetText());
  EXPECT_NE(std::u16string::npos, bar->detail_label()->GetText().find(u"click"));
  // The person holds the window: the glow is off and the cursor is gone.
  EXPECT_FALSE(overlay->cursor()->GetVisible());

  session->ReceiveView(MakeView(5, Phase::kHandedBack), ViewSource::kPoll);
  EXPECT_NE(std::u16string::npos,
            bar->detail_label()->GetText().find(u"look at the page again"));
}

IN_PROC_BROWSER_TEST_F(AgentControlBrowserTest, ButtonsAskTheControlPlane) {
  Load(browser());
  FakeBackend* backend = nullptr;
  AgentControlSession* session = Adopt(browser(), &backend);
  AgentControlOverlayView* overlay = OverlayOf(browser());
  ASSERT_NE(nullptr, overlay);

  session->ReceiveView(MakeView(1, Phase::kAgent), ViewSource::kPoll);
  overlay->bar()->primary_button()->button_controller()->NotifyClick();
  EXPECT_EQ(std::vector<std::string>({"takeover"}), backend->calls);

  session->ReceiveView(MakeView(2, Phase::kPerson), ViewSource::kPoll);
  overlay->bar()->primary_button()->button_controller()->NotifyClick();
  EXPECT_EQ(std::vector<std::string>({"takeover", "handback"}), backend->calls);

  session->ReceiveView(MakeView(3, Phase::kAgent), ViewSource::kPoll);
  overlay->bar()->stop_button()->button_controller()->NotifyClick();
  EXPECT_EQ(std::vector<std::string>({"takeover", "handback", "stop"}),
            backend->calls);
}

IN_PROC_BROWSER_TEST_F(AgentControlBrowserTest, ShortcutTakesOverAndHandsBack) {
  Load(browser());
  FakeBackend* backend = nullptr;
  AgentControlSession* session = Adopt(browser(), &backend);
  ASSERT_NE(nullptr, OverlayOf(browser()));
  session->ReceiveView(MakeView(1, Phase::kAgent), ViewSource::kPoll);

  // A page that swallows every key still cannot stop the shortcut.
  ASSERT_TRUE(content::ExecJs(Contents(browser()), R"(
    window.__keys = 0;
    for (const type of ['keydown', 'keyup', 'keypress']) {
      window.addEventListener(type, e => {
        ++window.__keys; e.preventDefault(); e.stopImmediatePropagation();
      }, true);
    }
  )"));
  Contents(browser())->Focus();
  PressTakeOverShortcut(browser());
  EXPECT_EQ(std::vector<std::string>({"takeover"}), backend->calls);

  session->ReceiveView(MakeView(2, Phase::kPerson), ViewSource::kPoll);
  PressTakeOverShortcut(browser());
  EXPECT_EQ(std::vector<std::string>({"takeover", "handback"}), backend->calls);
  // The page did not see the shortcut.
  EXPECT_EQ(0, content::EvalJs(Contents(browser()), "window.__keys"));
}

IN_PROC_BROWSER_TEST_F(AgentControlBrowserTest, PageClicksNeverTakeOver) {
  Load(browser());
  FakeBackend* backend = nullptr;
  AgentControlSession* session = Adopt(browser(), &backend);
  session->ReceiveView(MakeView(1, Phase::kAgent), ViewSource::kPoll);
  ASSERT_TRUE(content::ExecJs(Contents(browser()),
                              "window.__clicks = 0;"
                              "document.addEventListener('click', "
                              "() => ++window.__clicks);"));
  content::SimulateMouseClickAt(Contents(browser()), 0,
                                blink::WebMouseEvent::Button::kLeft,
                                gfx::Point(60, 60));
  content::SimulateMouseClickAt(Contents(browser()), 0,
                                blink::WebMouseEvent::Button::kLeft,
                                gfx::Point(300, 300));
  EXPECT_TRUE(backend->calls.empty());

  // Also while the person is in control: a click is just the page's click.
  session->ReceiveView(MakeView(2, Phase::kPerson), ViewSource::kPoll);
  content::SimulateMouseClickAt(Contents(browser()), 0,
                                blink::WebMouseEvent::Button::kLeft,
                                gfx::Point(60, 60));
  EXPECT_TRUE(backend->calls.empty());
  EXPECT_EQ(3, content::EvalJs(Contents(browser()), "window.__clicks"));
}

IN_PROC_BROWSER_TEST_F(AgentControlBrowserTest,
                       CursorGlidesThenReportsItIsThere) {
  Load(browser());
  FakeBackend* backend = nullptr;
  AgentControlSession* session = Adopt(browser(), &backend);
  AgentControlOverlayView* overlay = OverlayOf(browser());
  ASSERT_NE(nullptr, overlay);
  session->ReceiveView(MakeView(1, Phase::kAgent), ViewSource::kPoll);

  session->ReceiveView(WithClick(MakeView(2, Phase::kAgent), "a1", 400, 300),
                       ViewSource::kPoll);
  ASSERT_TRUE(overlay->cursor_target_for_testing().has_value());
  EXPECT_TRUE(overlay->cursor()->GetVisible());
  EXPECT_EQ(u"Clicking Continue", overlay->chip()->text());
  // The target is the middle of the page (400 of 800, 300 of 600).
  const gfx::PointF target = *overlay->cursor_target_for_testing();
  const gfx::Rect contents = Contents(browser())->GetContainerBounds();
  EXPECT_GT(target.x(), contents.width() / 2 - 40);
  EXPECT_LT(target.x(), contents.x() + contents.width());
  EXPECT_GT(target.y(), 0);

  // The agent is told once the cursor has arrived.
  ASSERT_TRUE(base::test::RunUntil([&] { return !backend->presented.empty(); }));
  EXPECT_EQ(std::vector<std::string>({"a1"}), backend->presented);
}

IN_PROC_BROWSER_TEST_F(AgentControlBrowserTest, CursorTargetIsInTheWindow) {
  Load(browser());
  FakeBackend* backend = nullptr;
  AgentControlSession* session = Adopt(browser(), &backend);
  AgentControlOverlayView* overlay = OverlayOf(browser());
  ASSERT_NE(nullptr, overlay);
  session->ReceiveView(MakeView(1, Phase::kAgent), ViewSource::kPoll);
  session->ReceiveView(WithClick(MakeView(2, Phase::kAgent), "a1", 0, 0),
                       ViewSource::kPoll);
  const gfx::PointF top_left = *overlay->cursor_target_for_testing();
  session->ReceiveView(WithClick(MakeView(3, Phase::kAgent), "a2", 800, 600),
                       ViewSource::kPoll);
  const gfx::PointF bottom_right = *overlay->cursor_target_for_testing();
  const gfx::Rect contents = Contents(browser())->GetContainerBounds();
  // The corners of the 800x600 viewport are the corners of the page area, so
  // the cursor follows a zoomed or scaled page.
  EXPECT_GT(bottom_right.x() - top_left.x(), contents.width() - 2);
  EXPECT_LT(bottom_right.x() - top_left.x(), contents.width() + 2);
  EXPECT_GT(bottom_right.y() - top_left.y(), contents.height() - 2);
  EXPECT_LT(bottom_right.y() - top_left.y(), contents.height() + 2);
}

IN_PROC_BROWSER_TEST_F(AgentControlBrowserTest,
                       NothingOfTheOverlayReachesThePage) {
  Load(browser());
  FakeBackend* backend = nullptr;
  AgentControlSession* session = Adopt(browser(), &backend);
  session->ReceiveView(MakeView(1, Phase::kAgent), ViewSource::kPoll);
  session->ReceiveView(WithClick(MakeView(2, Phase::kAgent), "a1", 100, 100),
                       ViewSource::kPoll);
  AgentControlOverlayView* overlay = OverlayOf(browser());
  ASSERT_NE(nullptr, overlay);
  ASSERT_TRUE(base::test::RunUntil([&] { return !backend->presented.empty(); }));

  // The page's own DOM holds nothing of the bar, the cursor or the chip.
  EXPECT_EQ(false, content::EvalJs(Contents(browser()),
                                   "document.documentElement.outerHTML"
                                   ".includes('Take over')"));
  // The surface the screenshot API reads is the page's own: no blue edge.
  content::RenderWidgetHostView* view =
      Contents(browser())->GetRenderWidgetHostView();
  ASSERT_NE(nullptr, view);
  SkBitmap bitmap;
  base::RunLoop run_loop;
  view->CopyFromSurface(
      gfx::Rect(), gfx::Size(), base::TimeDelta(),
      base::BindLambdaForTesting(
          [&](const content::CopyFromSurfaceResult& result) {
            if (result.has_value()) {
              bitmap = result->bitmap;
            }
            run_loop.Quit();
          }));
  run_loop.Run();
  ASSERT_FALSE(bitmap.drawsNothing());
  int blue_pixels = 0;
  for (int y = 0; y < bitmap.height(); ++y) {
    for (int x = 0; x < bitmap.width(); ++x) {
      const SkColor color = bitmap.getColor(x, y);
      if (SkColorGetB(color) > 200 && SkColorGetR(color) < 100) {
        ++blue_pixels;
      }
    }
  }
  EXPECT_EQ(0, blue_pixels);
}

// A window nobody watches (covered or hidden) never holds up the agent, and a
// person who wants reduced motion gets no glide.
IN_PROC_BROWSER_TEST_F(AgentControlBrowserTest, UnwatchedOverlayDoesNotWait) {
  Load(browser());
  auto session = std::make_unique<AgentControlSession>("space-unwatched");
  auto fake = std::make_unique<FakeBackend>();
  FakeBackend* backend = fake.get();
  session->SetBackend(std::move(fake));
  bool watching = false;
  AgentControlOverlayView overlay(
      session.get(),
      base::BindRepeating([] { return gfx::Rect(0, 0, 800, 600); }),
      base::BindLambdaForTesting([&] { return watching; }));
  overlay.SetBoundsRect(gfx::Rect(0, 0, 800, 600));
  ControlView view = MakeView(1, Phase::kAgent);
  view.space_id = "space-unwatched";
  session->ReceiveView(view, ViewSource::kPoll);
  ControlView click = WithClick(view, "u1", 500, 400);
  click.sequence = 2;
  session->ReceiveView(click, ViewSource::kPoll);
  // Not watching: the cursor is already there and the agent already told.
  EXPECT_FALSE(overlay.cursor_gliding_for_testing());
  EXPECT_EQ(std::vector<std::string>({"u1"}), backend->presented);
}

}  // namespace cloud_chrome::agent_control
