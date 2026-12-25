// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// What the person sees of local agents' Spaces: the start line, the needs-you
// card, the dot, the marks in the overview, the profile menu button and the
// switches in Settings.

#include "base/i18n/rtl.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/test/icu_test_util.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_notices.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_browsertest_base.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/startup/default_browser_prompt/default_browser_infobar_manager.h"
#include "components/infobars/content/content_infobar_manager.h"
#include "components/infobars/core/infobar.h"
#include "chrome/browser/ui/views/cloud_chrome/agent_notice_controller.h"
#include "chrome/browser/ui/views/cloud_chrome/agent_notice_view.h"
#include "chrome/browser/ui/views/cloud_chrome/space_overview_view.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/profiles/profile_menu_coordinator.h"
#include "chrome/browser/ui/views/profiles/profile_menu_view_base.h"
#include "chrome/browser/ui/views/toolbar/toolbar_view.h"
#include "chrome/test/base/ui_test_utils.h"
#include "ui/events/base_event_utils.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/test/button_test_api.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"

namespace cloud_chrome::local_agent {
namespace {

using views::AgentNoticeCardView;
using views::AgentNoticeController;
using views::AgentStartNoticeView;

class AgentNoticeBrowserTest : public LocalAgentBrowserTest {
 protected:
  BrowserView* view() {
    return BrowserView::GetBrowserViewForBrowser(browser());
  }
  static AgentNoticeController* NoticesOf(BrowserWindowInterface* window) {
    return BrowserView::GetBrowserViewForBrowser(window)
        ->agent_notices_for_testing();
  }
  AgentNoticeController* notices() { return NoticesOf(browser()); }
  AgentNoticeCardView* card() { return notices()->card_for_testing(); }
  AgentStartNoticeView* start() {
    return notices()->start_notice_for_testing();
  }
  ::views::View* spaces_button() { return view()->toolbar()->spaces_button(); }

  bool DotShown() {
    ::views::View* dot = notices()->dot_for_testing();
    return dot && dot->GetVisible();
  }

  std::u16string SpacesName() {
    return spaces_button()->GetViewAccessibility().GetCachedName();
  }

  // Has the agent ask the person to take over.
  void Ask(Client& client, const std::string& reason = "") {
    const std::string task = CreateTask(client);
    base::DictValue params;
    if (!reason.empty()) {
      params.Set("reason", reason);
    }
    const base::DictValue receipt =
        Run(client, "task.interrupt", std::move(params), "", task);
    EXPECT_EQ("applied", Field(receipt, "status")) << Text(receipt);
  }

  // A session whose Space needs the person.
  std::unique_ptr<Client> Asking(const std::string& name,
                                 const std::string& reason = "") {
    auto client = Connect();
    EXPECT_TRUE(CreateSpace(*client, name));
    Ask(*client, reason);
    return client;
  }

  bool CardShown() {
    return base::test::RunUntil([&] { return card() != nullptr; });
  }
  bool CardGone() {
    return base::test::RunUntil([&] { return card() == nullptr; });
  }

  std::vector<std::u16string> CardTexts() {
    std::vector<std::u16string> texts;
    for (std::u16string text : card()->TextsForTesting()) {
      std::erase_if(text,
                    [](char16_t c) { return c == 0x2068 || c == 0x2069; });
      texts.push_back(std::move(text));
    }
    return texts;
  }

  static std::u16string Plain(std::u16string_view text) {
    std::u16string plain(text);
    std::erase_if(plain, [](char16_t c) { return c == 0x2068 || c == 0x2069; });
    return plain;
  }

  // Every request is wrapped, none cut short.
  static void ExpectNothingCut(::views::View* parent) {
    for (::views::View* child : parent->children()) {
      auto* label = ::views::AsViewClass<::views::Label>(child);
      if (label && label->GetMultiLine()) {
        EXPECT_FALSE(label->IsDisplayTextTruncated()) << label->GetText();
        EXPECT_GE(label->height(),
                  label->GetHeightForWidth(label->width()));
      }
      ExpectNothingCut(child);
    }
  }

  static std::u16string Name(::views::View* view) {
    return view->GetViewAccessibility().GetCachedName();
  }

  // The card ends where the Spaces button ends, at least 8 from the edge.
  int ExpectedEnd() {
    return std::min(spaces_button()->GetBoundsInScreen().right(),
                    view()->GetBoundsInScreen().right() - 8);
  }

  void Press(::views::Button* button) {
    ::views::test::ButtonTestApi(button).NotifyClick(
        ui::MouseEvent(ui::EventType::kMousePressed, gfx::Point(), gfx::Point(),
                       ui::EventTimeForNow(), ui::EF_LEFT_MOUSE_BUTTON,
                       ui::EF_LEFT_MOUSE_BUTTON));
  }

  // The card is inside the window, under the toolbar.
  void ExpectCardInPlace() {
    EXPECT_GE(card()->x(), 8);
    EXPECT_LE(card()->bounds().right(), view()->width() - 8);
    EXPECT_GT(card()->height(), 60);
    EXPECT_LE(card()->bounds().bottom(), view()->height());
  }

  base::FilePath AddProfile(const std::string& directory,
                            const std::u16string& name) {
    ProfileManager* manager = g_browser_process->profile_manager();
    const base::FilePath path = manager->user_data_dir().AppendASCII(directory);
    profiles::testing::CreateProfileSync(manager, path);
    Entry(path)->SetLocalProfileName(name, false);
    return path;
  }
};

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, StartIsSaidOnceAndGoes) {
  TurnOn();
  content::WebContents* page =
      browser()->GetTabStripModel()->GetActiveWebContents();
  page->Focus();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Book the 9am train"));
  ASSERT_TRUE(base::test::RunUntil([&] { return start() != nullptr; }));
  EXPECT_EQ(u"Agent started \"Book the 9am train\"",
            Plain(start()->text_label()->GetText()));
  // An empty profile holds nothing of the person's, so it is not named.
  EXPECT_FALSE(start()->profile_label()->GetVisible());
  EXPECT_FALSE(start()->GetCanProcessEventsWithinSubtree());
  EXPECT_LE(start()->bounds().right(), view()->width() - 8);
  EXPECT_EQ(browser(), switcher()->visible_space());
  EXPECT_FALSE(AgentWindow()->GetWindow()->IsVisible());
  ASSERT_EQ(1u, notices()->announcements_for_testing().size());
  EXPECT_EQ(u"Agent started \"Book the 9am train\"",
            Plain(notices()->announcements_for_testing()[0]));
  EXPECT_FALSE(card());
  EXPECT_FALSE(DotShown());

  // Another task in the same Space is not news.
  CreateTask(*client);
  ASSERT_TRUE(base::test::RunUntil([&] { return start() == nullptr; }));
  content::RunAllTasksUntilIdle();
  EXPECT_FALSE(start());
  EXPECT_EQ(1u, notices()->announcements_for_testing().size());
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, StartsInOneSecondShareALine) {
  const base::FilePath work = AddProfile("Work", u"Work");
  TurnOn();
  Allow(work, true);
  auto first = Connect();
  auto second = Connect();
  OpenSpace(*first, "One", base::DictValue().Set("profile", "Work"));
  OpenSpace(*second, "Two", base::DictValue().Set("profile", "Work"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return start() && start()->text_label()->GetText() == u"2 agents started";
  }));
  EXPECT_EQ(u"\u00b7 Work", Plain(start()->profile_label()->GetText()));
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, StartNamesTheProfile) {
  const std::u16string name(u"A very long profile name of a team");
  const base::FilePath work = AddProfile("Work", name);
  TurnOn();
  Allow(work, true);
  auto client = Connect();
  OpenSpace(*client, std::string(80, 'w'));
  ASSERT_TRUE(base::test::RunUntil([&] { return start() != nullptr; }));
  EXPECT_EQ(u"\u00b7 " + name, Plain(start()->profile_label()->GetText()));
  EXPECT_LE(start()->profile_label()->width(),
            AgentStartNoticeView::kMaxProfileWidth);
  EXPECT_GT(start()->profile_label()->width(), 40);
  EXPECT_LE(start()->width(), AgentNoticeCardView::kWidth);
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, CardOpensTheSpace) {
  TurnOn();
  auto client =
      Asking("Book the 9am train", "Please sign in to the train site");
  ASSERT_TRUE(CardShown());
  EXPECT_EQ((std::vector<std::u16string>{
                u"Agent needs you", u"Book the 9am train", u"Empty profile",
                u"The agent says: \"Please sign in to the train site\""}),
            CardTexts());
  ExpectCardInPlace();
  EXPECT_EQ(AgentNoticeCardView::kWidth, card()->width());
  EXPECT_EQ(ExpectedEnd(), card()->GetBoundsInScreen().right());
  // Nothing took focus or came up.
  EXPECT_FALSE(card()->Contains(view()->GetFocusManager()->GetFocusedView()));
  EXPECT_EQ(browser(), switcher()->visible_space());
  EXPECT_TRUE(DotShown());
  EXPECT_EQ(u"Spaces, 1 agent needs you", SpacesName());
  ASSERT_EQ(1u, notices()->announcements_for_testing().size());
  EXPECT_EQ(
      u"Agent needs you: Book the 9am train, empty profile. The agent says: "
      u"\"Please sign in to the train site\"",
      Plain(notices()->announcements_for_testing()[0]));
  ::views::LabelButton* open = card()->open_buttons_for_testing()[0];
  EXPECT_EQ(u"Open Space", open->GetText());
  EXPECT_EQ(u"Open Space Book the 9am train",
            open->GetViewAccessibility().GetCachedName());

  BrowserWindowInterface* window = AgentWindow();
  Press(open);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return switcher()->visible_space() == window; }));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !NoticesOf(window)->card_for_testing() && !card(); }));
  // Opening is not handing back.
  EXPECT_EQ(agent_control::Phase::kPerson, Bar(*client)->phase());
  // The dot is back after leaving.
  switcher()->SwitchTo(browser());
  ASSERT_TRUE(base::test::RunUntil([&] { return DotShown(); }));
  EXPECT_FALSE(card());
  // Not announced again.
  EXPECT_EQ(1u, notices()->announcements_for_testing().size());
  Bar(*client)->HandBack();
  ASSERT_TRUE(base::test::RunUntil([&] { return !DotShown(); }));
  EXPECT_EQ(u"Spaces", SpacesName());
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, DismissLeavesTheDot) {
  TurnOn();
  auto client = Asking("Errand", "<b>bold</b> <a href='x'>link</a>");
  ASSERT_TRUE(CardShown());
  // The agent's markup is shown as text.
  EXPECT_EQ(u"The agent says: \"<b>bold</b> <a href='x'>link</a>\"",
            CardTexts().back());
  Press(::views::AsViewClass<::views::Button>(
      card()->dismiss_button_for_testing()));
  ASSERT_TRUE(CardGone());
  EXPECT_TRUE(DotShown());
  EXPECT_EQ(agent_control::Phase::kPerson, Bar(*client)->phase());
  Bar(*client)->Stop();
  ASSERT_TRUE(base::test::RunUntil([&] { return !DotShown(); }));
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, CardGoesWithTheNeed) {
  TurnOn();
  auto client = Asking("Errand");
  ASSERT_TRUE(CardShown());
  // Without a reason that line is left out.
  EXPECT_EQ((std::vector<std::u16string>{u"Agent needs you", u"Errand",
                                         u"Empty profile"}),
            CardTexts());
  // The program goes away.
  Leave(*client);
  ASSERT_TRUE(CardGone());
  EXPECT_FALSE(DotShown());

  // It comes back and waits: fixed words, and within ten minutes only the dot.
  client = Connect();
  OpenSpace(*client, "Errand");
  ASSERT_TRUE(base::test::RunUntil([&] { return DotShown(); }));
  EXPECT_FALSE(card());

  // The window closes.
  AgentWindow()->GetWindow()->Close();
  ASSERT_TRUE(base::test::RunUntil([&] { return !DotShown(); }));
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, WaitingAgentAsksToContinue) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Errand"));
  Bar(*client)->Takeover();
  WaitForPhase(*client, agent_control::Phase::kPerson);
  content::RunAllTasksUntilIdle();
  // Taking over oneself asks nothing.
  EXPECT_FALSE(card());
  EXPECT_FALSE(DotShown());
  Leave(*client);
  client = Connect();
  OpenSpace(*client, "Errand");
  ASSERT_TRUE(CardShown());
  EXPECT_EQ(
      u"An agent wants to continue here. Open the Space and press Hand "
      u"back to allow it.",
      CardTexts().back());
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, SeveralShareOneCard) {
  const base::FilePath work = AddProfile("Work", u"Work");
  TurnOn();
  auto first = Asking("Compare prices for a standing desk in every shop",
                      "Choose a size, a colour and a way to deliver it");
  Allow(work, true);
  auto second = Connect();
  OpenSpace(*second, "Book the 9am train",
            base::DictValue().Set("profile", "Work"));
  Ask(*second, "Please sign in");
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return card() && card()->rows().size() == 2; }));
  // Newest first.
  EXPECT_EQ((std::vector<std::u16string>{
                u"2 agents need you", u"Book the 9am train", u" \u00b7 Work",
                u"The agent says: \"Please sign in\"",
                u"Compare prices for a standing desk in every shop",
                u" \u00b7 Empty profile",
                u"The agent says: \"Choose a size, a colour and a way to "
                u"deliver it\""}),
            CardTexts());
  // Long texts are cut short, never the buttons.
  view()->GetWidget()->LayoutRootViewIfNecessary();
  for (::views::LabelButton* button : card()->open_buttons_for_testing()) {
    EXPECT_EQ(button->GetPreferredSize().width(), button->width());
    EXPECT_LE(button->bounds().right(), button->parent()->width());
    EXPECT_LE(button->parent()->bounds().right(), card()->width());
  }
  EXPECT_EQ(2u, card()->open_buttons_for_testing().size());
  EXPECT_FALSE(card()->show_all_button_for_testing());
  ExpectNothingCut(card());
  EXPECT_EQ(u"Spaces, 2 agents need you", SpacesName());
  ExpectCardInPlace();

  auto third = Asking("Third");
  auto fourth = Asking("Fourth");
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return card() && card()->rows().size() == 4; }));
  EXPECT_EQ(3u, card()->open_buttons_for_testing().size());
  ASSERT_TRUE(card()->show_all_button_for_testing());
  Press(card()->show_all_button_for_testing());
  // The overview shows the marks itself.
  ASSERT_TRUE(CardGone());

  Press(::views::AsViewClass<::views::Button>(spaces_button()));
  ASSERT_TRUE(CardShown());
  Press(::views::AsViewClass<::views::Button>(
      card()->dismiss_button_for_testing()));
  ASSERT_TRUE(CardGone());
  EXPECT_TRUE(DotShown());
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, OverviewMarksTheSpace) {
  TurnOn();
  auto client = Asking("Errand");
  ASSERT_TRUE(CardShown());
  view()->ToggleSpacesOverview();
  ASSERT_TRUE(CardGone());
  std::vector<std::u16string> names;
  auto walk = [&](auto&& self, ::views::View* parent) -> void {
    for (::views::View* child : parent->children()) {
      if (::views::IsViewClass<::views::Button>(child)) {
        names.emplace_back(child->GetViewAccessibility().GetCachedName());
      }
      self(self, child);
    }
  };
  walk(walk, view());
  EXPECT_TRUE(std::ranges::contains(names, u"Errand, Empty profile, needs you"))
      << base::UTF16ToUTF8(base::JoinString(names, u" | "));
  Bar(*client)->HandBack();
  ASSERT_TRUE(base::test::RunUntil([&] {
    names.clear();
    walk(walk, view());
    return std::ranges::contains(names, u"Errand, Empty profile");
  }));
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, LongAndRightToLeftTexts) {
  const base::FilePath work =
      AddProfile("Work", u"\u05e2\u05d1\u05d5\u05d3\u05d4");
  TurnOn();
  Allow(work, true);
  std::string reason;
  for (int i = 0; i < 25; ++i) {
    reason += "please ";
  }
  auto client = Asking(std::string(80, 'n'), reason);
  ASSERT_TRUE(CardShown());
  ExpectCardInPlace();
  EXPECT_EQ(AgentNoticeCardView::kWidth, card()->width());
  EXPECT_LE(card()->height(), 240);

  // A narrow window: the card shrinks with it and the button keeps its size.
  const int button = card()->open_buttons_for_testing()[0]->width();
  view()->SetSize(gfx::Size(300, view()->height()));
  EXPECT_EQ(300 - 16, card()->width());
  EXPECT_EQ(button, card()->open_buttons_for_testing()[0]->width());
  view()->GetWidget()->LayoutRootViewIfNecessary();

  base::test::ScopedRestoreICUDefaultLocale locale("he");
  ASSERT_TRUE(base::i18n::IsRTL());
  view()->SetSize(gfx::Size(900, view()->height()));
  view()->InvalidateLayout();
  view()->GetWidget()->LayoutRootViewIfNecessary();
  notices()->Place();
  // At the button's end, which is on the left now.
  EXPECT_EQ(std::max(spaces_button()->GetBoundsInScreen().x(),
                     view()->GetBoundsInScreen().x() + 8),
            card()->GetBoundsInScreen().x());
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, FullScreen) {
  TurnOn();
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(Url("/page"))));
  content::WebContents* page =
      browser()->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(page, "document.body.requestFullscreen()"));
  ui_test_utils::FullscreenWaiter(browser(), {.tab_fullscreen = true}).Wait();
  // Not over a video: the start is dropped, the card waits.
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Errand"));
  Ask(*client);
  content::RunAllTasksUntilIdle();
  EXPECT_FALSE(card());
  EXPECT_FALSE(start());
  ASSERT_TRUE(content::ExecJs(page, "document.exitFullscreen()"));
  ui_test_utils::FullscreenWaiter(browser(), {.tab_fullscreen = false}).Wait();
  ASSERT_TRUE(CardShown());

  // The person's own full screen: the card stays, at the top end.
  ui_test_utils::ToggleFullscreenModeAndWait(browser());
  ASSERT_TRUE(view()->IsFullscreen());
  ASSERT_TRUE(CardShown());
  ExpectCardInPlace();
  auto other = Connect();
  ASSERT_TRUE(CreateSpace(*other, "Quiet"));
  content::RunAllTasksUntilIdle();
  base::RunLoop run_loop;
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), base::Milliseconds(1500));
  run_loop.Run();
  EXPECT_FALSE(start());
  ui_test_utils::ToggleFullscreenModeAndWait(browser());
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, KeyboardReachesAndDismisses) {
  TurnOn();
  content::WebContents* page =
      browser()->GetTabStripModel()->GetActiveWebContents();
  auto client = Asking("Errand");
  ASSERT_TRUE(CardShown());
  page->Focus();
  std::vector<::views::View*> panes;
  view()->GetAccessiblePanes(&panes);
  ASSERT_TRUE(
      std::ranges::contains(panes, static_cast<::views::View*>(card())));
  AgentNoticeCardView* pane = card();
  ASSERT_TRUE(pane->SetPaneFocusAndFocusDefault());
  ASSERT_TRUE(pane->Contains(view()->GetFocusManager()->GetFocusedView()));
  EXPECT_TRUE(view()->GetFocusManager()->ProcessAccelerator(
      ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE)));
  ASSERT_TRUE(CardGone());
  EXPECT_FALSE(pane->Contains(view()->GetFocusManager()->GetFocusedView()));
  EXPECT_TRUE(DotShown());
}

// A new request while the person is at the card goes below, and the button
// they are on stays theirs.
IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, FocusSurvivesANewRequest) {
  TurnOn();
  content::WebContents* page =
      browser()->GetTabStripModel()->GetActiveWebContents();
  auto first = Asking("First");
  ASSERT_TRUE(CardShown());
  page->Focus();
  ASSERT_TRUE(card()->SetPaneFocusAndFocusDefault());
  card()->open_buttons_for_testing()[0]->RequestFocus();
  ASSERT_TRUE(card()->SetPaneFocus(card()->open_buttons_for_testing()[0]));
  auto second = Asking("Second");
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return card() && card()->rows().size() == 2; }));
  EXPECT_EQ(first->space_id, card()->rows()[0].space_id);
  EXPECT_EQ(card()->open_buttons_for_testing()[0],
            view()->GetFocusManager()->GetFocusedView());
  EXPECT_TRUE(view()->GetFocusManager()->ProcessAccelerator(
      ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE)));
  ASSERT_TRUE(CardGone());
}

// The find bar hangs where the card does: the card goes below it.
IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, CardMakesRoomForTheFindBar) {
  TurnOn();
  auto client = Asking("Errand", "Please sign in");
  ASSERT_TRUE(CardShown());
  const int top = card()->y();
  chrome::Find(browser());
  ASSERT_TRUE(base::test::RunUntil([&] { return card()->y() > top; }));
  chrome::CloseFind(browser());
  ASSERT_TRUE(base::test::RunUntil([&] { return card()->y() == top; }));
}

// The bar inside the Space shows the whole request.
IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, BarShowsTheWholeRequest) {
  TurnOn();
  std::string reason;
  for (int i = 0; i < 24; ++i) {
    reason += "sign in ";
  }
  auto client = Asking("Errand", reason);
  BrowserWindowInterface* window = AgentWindow();
  switcher()->SwitchTo(window);
  ::views::Label* detail = nullptr;
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto walk = [&](auto&& self, ::views::View* parent) -> void {
      for (::views::View* child : parent->children()) {
        auto* label = ::views::AsViewClass<::views::Label>(child);
        if (label && label->GetText().starts_with(u"The agent says") &&
            label->IsDrawn() && label->height() > 0 &&
            parent->parent()->GetClassName() == "AgentControlBarView") {
          detail = label;
        }
        self(self, child);
      }
    };
    walk(walk, BrowserView::GetBrowserViewForBrowser(window));
    return detail != nullptr;
  }));
  BrowserView::GetBrowserViewForBrowser(window)
      ->GetWidget()
      ->LayoutRootViewIfNecessary();
  EXPECT_FALSE(detail->IsDisplayTextTruncated());
  EXPECT_GT(detail->height(), 2 * detail->GetLineHeight() - 1);
}

// Alt+S goes between the person's own Spaces, not to one of an agent's that
// they have never opened and that asks nothing.
IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, QuickSwitchSkipsUnseenSpaces) {
  TurnOn();
  auto client = Connect();
  ASSERT_TRUE(CreateSpace(*client, "Quiet"));
  BrowserWindowInterface* agents = AgentWindow();
  view()->ToggleSpacesOverview();
  ASSERT_TRUE(view()->IsSpacesOverviewOpen());
  views::SpaceOverviewView* overview = view()->spaces_overview_for_testing();
  ASSERT_EQ(2u, overview->tile_count_for_testing());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !overview->is_animating_for_testing(); }));
  auto highlighted = [&] {
    return overview->tile_window_for_testing(
        *overview->highlighted_index_for_testing());
  };
  overview->StartOrAdvanceQuickSwitch(/*reverse=*/false);
  EXPECT_EQ(browser(), highlighted());
  // Once it needs them it is one of theirs to go to.
  Ask(*client);
  content::RunAllTasksUntilIdle();
  overview->StartOrAdvanceQuickSwitch(/*reverse=*/false);
  EXPECT_EQ(agents, highlighted());
  view()->ToggleSpacesOverview();
}

// The menu's "Close this profile" closes the agents' Spaces too, and says so.
IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, ProfileMenuNamesAgentSpaces) {
  Profile* profile = browser()->GetProfile();
  const base::FilePath work = AddProfile("Work", u"Work");
  CreateBrowser(g_browser_process->profile_manager()->GetProfileByPath(work));
  TurnOn();
  Allow(profile->GetPath(), true);
  auto client = Connect();
  OpenSpace(*client, "Errand",
            base::DictValue().Set("profile", Entry(profile->GetPath())
                                                 ->GetName()));
  browser()->GetWindow()->Activate();
  auto* coordinator = ProfileMenuCoordinator::From(browser());
  coordinator->Show(/*is_source_accelerator=*/false);
  ASSERT_TRUE(base::test::RunUntil([&] { return coordinator->IsShowing(); }));
  std::vector<std::u16string> names;
  auto walk = [&](auto&& self, ::views::View* parent) -> void {
    for (::views::View* child : parent->children()) {
      if (::views::IsViewClass<::views::Button>(child)) {
        names.push_back(Name(child));
      }
      self(self, child);
    }
  };
  walk(walk, coordinator->GetProfileMenuViewBaseForTesting());
  EXPECT_TRUE(std::ranges::any_of(names, [](const std::u16string& name) {
    return name == u"Close profile and 1 agent Space";
  })) << base::UTF16ToUTF8(base::JoinString(names, u" | "));
}

IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, ProfileMenuOpensTheList) {
  auto button = [&]() -> ::views::Button* {
    auto* coordinator = ProfileMenuCoordinator::From(browser());
    coordinator->Show(/*is_source_accelerator=*/false);
    EXPECT_TRUE(base::test::RunUntil([&] { return coordinator->IsShowing(); }));
    ::views::Button* found = nullptr;
    auto walk = [&](auto&& self, ::views::View* parent) -> void {
      for (::views::View* child : parent->children()) {
        auto* candidate = ::views::AsViewClass<::views::Button>(child);
        if (candidate && Name(candidate).starts_with(u"Agents can use")) {
          found = candidate;
        }
        self(self, child);
      }
    };
    walk(walk, coordinator->GetProfileMenuViewBaseForTesting());
    return found;
  };
  auto close = [&] {
    auto* coordinator = ProfileMenuCoordinator::From(browser());
    coordinator->GetProfileMenuViewBaseForTesting()->GetWidget()->Close();
    EXPECT_TRUE(
        base::test::RunUntil([&] { return !coordinator->IsShowing(); }));
  };
  EXPECT_FALSE(button());
  close();
  TurnOn();
  ASSERT_TRUE(button());
  EXPECT_EQ(u"Agents can use this profile: Off", Name(button()));
  close();
  Allow(browser()->GetProfile()->GetPath(), true);
  ::views::Button* on = button();
  ASSERT_TRUE(on);
  EXPECT_EQ(u"Agents can use this profile: On", Name(on));
  Press(on);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return browser()
        ->GetTabStripModel()
        ->GetActiveWebContents()
        ->GetVisibleURL()
        .spec()
        .starts_with("chrome://settings/labs");
  }));
  // The button itself changes nothing.
  EXPECT_TRUE(
      Entry(browser()->GetProfile()->GetPath())->AreLocalAgentsAllowed());
  // The list is in view, on this profile's switch.
  content::WebContents* settings =
      browser()->GetTabStripModel()->GetActiveWebContents();
  EXPECT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(settings, R"JS(
        (() => {
          const find = root => root.querySelector?.('settings-labs-page') ??
              [...root.querySelectorAll('*')].reduce(
                  (found, e) =>
                      found ?? (e.shadowRoot ? find(e.shadowRoot) : null),
                  null);
          const page = find(document);
          const title =
              page?.shadowRoot.querySelector('#localAgentsListTitle');
          const focused = page?.shadowRoot.activeElement?.id ?? '';
          return !!title && title.getBoundingClientRect().top >= 0 &&
              title.getBoundingClientRect().bottom <= innerHeight &&
              focused.startsWith('agentSwitch-');
        })())JS")
        .ExtractBool();
  }));
}

// The bar that asks to be the default browser is the person's, not an
// agent's: not in its window, in neither kind of profile, nor in a tab opened
// there later.
IN_PROC_BROWSER_TEST_F(AgentNoticeBrowserTest, NoDefaultBrowserBarForAgents) {
  auto bars = [](BrowserWindowInterface* window, int index) {
    std::string ids;
    for (infobars::InfoBar* bar :
         infobars::ContentInfoBarManager::FromWebContents(
             window->GetTabStripModel()->GetWebContentsAt(index))
             ->infobars()) {
      ids += base::NumberToString(bar->delegate()->GetIdentifier()) + " ";
    }
    return ids;
  };
  const std::string asking =
      base::NumberToString(
          infobars::InfoBarDelegate::DEFAULT_BROWSER_INFOBAR_DELEGATE) +
      " ";
  TurnOn();
  auto temporary = Connect();
  OpenSpace(*temporary, "Empty");
  BrowserWindowInterface* empty = WindowOf(temporary->space_id);
  Allow(browser()->GetProfile()->GetPath(), true);
  auto shared = Connect();
  OpenSpace(*shared, "Own");
  BrowserWindowInterface* own = WindowOf(shared->space_id);
  ASSERT_TRUE(empty);
  ASSERT_TRUE(own);
  ASSERT_EQ(browser()->GetProfile(), own->GetProfile());

  DefaultBrowserInfoBarManager manager;
  manager.Show(/*can_pin_to_taskbar=*/false);
  EXPECT_EQ(asking, bars(browser(), 0));
  EXPECT_EQ("", bars(empty, 0));
  EXPECT_EQ("", bars(own, 0));
  chrome::AddTabAt(own, GURL("about:blank"), -1, true);
  content::RunAllTasksUntilIdle();
  EXPECT_EQ("", bars(own, 1));
  manager.CloseAll();
}

}  // namespace
}  // namespace cloud_chrome::local_agent
