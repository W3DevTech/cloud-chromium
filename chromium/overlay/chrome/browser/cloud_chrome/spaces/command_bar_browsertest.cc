// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// In-process browser tests for the Space-aware command bar (WP-11, Step 1).
//
// What these tests drive. The bar is opened through the same entry points a
// user reaches: IDC_NEW_TAB (the command Cmd+T dispatches) and the kActionNewTab
// action (what the sidebar and horizontal "+" buttons invoke). They are labelled
// "command dispatch" and are NOT key-event tests: they bypass the Cocoa menu key
// equivalent and key-repeat suppression, which only a macOS run can cover.
//
// Rows are read and executed through CommandBarService, the object the WebUI
// page handler forwards to. The page's Query/Execute path is exactly these two
// calls, so a row executed here goes through the same token and lease checks as
// a click in the page. The page DOM itself is not inspected.
//
// The bar is shown against a real CommandBarHost, so the bubble widget, its
// accessible title/role and Esc handling are real. Nothing here proves macOS
// behavior; Linux runs under a single Xvfb display with no window manager.

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "base/command_line.h"
#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/test_future.h"
#include "base/time/time.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_features.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/cloud_chrome/spaces/space_sidebar_controller.h"
#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/views/omnibox/omnibox_view_views.h"
#include "components/prefs/pref_service.h"
#include "chrome/browser/ui/actions/chrome_action_id.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_actions.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/embedder_browser_window_features.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/location_bar/location_bar_view.h"
#include "chrome/grit/generated_resources.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/accessibility/ax_enums.mojom.h"
#include "ui/actions/actions.h"
#include "ui/base/base_window.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/events/keycodes/dom/dom_key.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/views/controls/button/label_button.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/view.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"
#include "url/gurl.h"

// Note: inside cloud_chrome::*, an unqualified `views::` names
// cloud_chrome::views, so every Views type below is spelled ::views::.
namespace cloud_chrome::command_bar {

namespace {

using spaces::SpaceBrowserService;
using spaces::SpaceControlLeaseRegistry;

// The page issues its own Query ids from 1. Test queries start far above them,
// so a query the real page sends can never supersede a test query (the service
// drops any id that is not newer than the last accepted one).
constexpr uint64_t kFirstTestQueryId = 1'000'000;

SpaceBrowserService* GetSpaceService() {
  return g_browser_process->GetFeatures()->space_browser_service();
}

// The window's command bar model, or null when the window must keep stock
// new-tab behavior (flag off, off-the-record, no Space service, ...).
CommandBarService* GetBar(BrowserWindowInterface* window) {
  EmbedderBrowserWindowFeatures* features =
      EmbedderBrowserWindowFeatures::From(window);
  return features ? features->command_bar_service() : nullptr;
}

// Records every snapshot and reset the service publishes, like the page does.
class SnapshotRecorder : public CommandBarService::Observer {
 public:
  explicit SnapshotRecorder(CommandBarService* service)
      : service_(service->GetWeakPtr()) {
    service->AddObserver(this);
  }
  SnapshotRecorder(const SnapshotRecorder&) = delete;
  SnapshotRecorder& operator=(const SnapshotRecorder&) = delete;
  ~SnapshotRecorder() override { Stop(); }

  // Detaches. Call before the window (and so the service) is closed.
  void Stop() {
    if (service_) {
      service_->RemoveObserver(this);
    }
    service_.reset();
  }

  const std::vector<CommandBarSnapshot>& snapshots() const {
    return snapshots_;
  }
  int resets() const { return resets_; }

  // CommandBarService::Observer:
  void OnItemsChanged(const CommandBarSnapshot& snapshot) override {
    snapshots_.push_back(snapshot);
  }
  void OnReset() override { ++resets_; }

 private:
  base::WeakPtr<CommandBarService> service_;
  std::vector<CommandBarSnapshot> snapshots_;
  int resets_ = 0;
};

std::vector<const CommandBarItem*> RowsOfKind(const CommandBarSnapshot& snapshot,
                                              CommandBarItemKind kind) {
  std::vector<const CommandBarItem*> rows;
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == kind) {
      rows.push_back(&item);
    }
  }
  return rows;
}

const CommandBarItem* FindRow(const CommandBarSnapshot& snapshot,
                              CommandBarItemKind kind,
                              std::string_view title) {
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == kind && item.title == title) {
      return &item;
    }
  }
  return nullptr;
}

const CommandBarItem* FindFirstRow(const CommandBarSnapshot& snapshot,
                                   CommandBarItemKind kind) {
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == kind) {
      return &item;
    }
  }
  return nullptr;
}

// True when any text the page would receive for `item` contains `needle`.
bool RowMentions(const CommandBarItem& item, std::string_view needle) {
  return item.title.find(needle) != std::string::npos ||
         item.subtitle.find(needle) != std::string::npos ||
         item.url.find(needle) != std::string::npos ||
         item.disabled_explanation.find(needle) != std::string::npos;
}

bool SnapshotMentions(const CommandBarSnapshot& snapshot,
                      std::string_view needle) {
  return std::ranges::any_of(snapshot.items, [&](const CommandBarItem& item) {
    return RowMentions(item, needle);
  });
}

void SpinFor(base::TimeDelta delay) {
  base::RunLoop run_loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), delay);
  run_loop.Run();
}

// The live command bar bubble hosted by `window`, or null. Identified by the
// accessible title CommandBarHost sets on its widget delegate.
::views::Widget* FindBarWidget(BrowserWindowInterface* window) {
  ui::BaseWindow* base_window = window->GetWindow();
  if (!base_window) {
    return nullptr;
  }
  ::views::Widget* browser_widget =
      ::views::Widget::GetWidgetForNativeWindow(base_window->GetNativeWindow());
  if (!browser_widget) {
    return nullptr;
  }
  const std::u16string title =
      l10n_util::GetStringUTF16(IDS_CLOUD_CHROME_COMMAND_BAR_TITLE);
  ::views::Widget::Widgets candidates =
      ::views::Widget::GetAllOwnedWidgets(browser_widget->GetNativeView());
  candidates.merge(
      ::views::Widget::GetAllChildWidgets(browser_widget->GetNativeView()));
  for (::views::Widget* widget : candidates) {
    if (widget == browser_widget || widget->IsClosed() ||
        !widget->widget_delegate()) {
      continue;
    }
    if (widget->widget_delegate()->GetAccessibleWindowTitle() == title) {
      return widget;
    }
  }
  return nullptr;
}

int CountBarWidgets(BrowserWindowInterface* window) {
  ui::BaseWindow* base_window = window->GetWindow();
  ::views::Widget* browser_widget =
      base_window ? ::views::Widget::GetWidgetForNativeWindow(
                        base_window->GetNativeWindow())
                  : nullptr;
  if (!browser_widget) {
    return 0;
  }
  const std::u16string title =
      l10n_util::GetStringUTF16(IDS_CLOUD_CHROME_COMMAND_BAR_TITLE);
  ::views::Widget::Widgets candidates =
      ::views::Widget::GetAllOwnedWidgets(browser_widget->GetNativeView());
  candidates.merge(
      ::views::Widget::GetAllChildWidgets(browser_widget->GetNativeView()));
  return static_cast<int>(std::ranges::count_if(candidates, [&](::views::Widget* widget) {
    return widget != browser_widget && !widget->IsClosed() &&
           widget->widget_delegate() &&
           widget->widget_delegate()->GetAccessibleWindowTitle() == title;
  }));
}

content::WebContents* FindWebContents(::views::View* view) {
  if (auto* web_view = ::views::AsViewClass<::views::WebView>(view)) {
    if (web_view->web_contents()) {
      return web_view->web_contents();
    }
  }
  for (::views::View* child : view->children()) {
    if (content::WebContents* contents = FindWebContents(child)) {
      return contents;
    }
  }
  return nullptr;
}

// Invokes the action the sidebar and horizontal "+" buttons are bound to.
void InvokeNewTabAction(BrowserWindowInterface* window) {
  actions::ActionItem* action = actions::ActionManager::Get().FindAction(
      kActionNewTab, BrowserActions::From(window)->root_action_item());
  ASSERT_NE(action, nullptr);
  action->InvokeAction();
}

}  // namespace

class CommandBarBrowserTest : public InProcessBrowserTest {
 public:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }
  CommandBarBrowserTest() {
    // Must be set before the first window exists: the bar is created per
    // window in EmbedderBrowserWindowFeatures::Init.
    feature_list_.InitAndEnableFeature(kCloudChromeCommandBar);
  }

 protected:
  // Creates a persistent local Space and waits for its window. Returns the id,
  // or an empty string on timeout.
  std::string CreateLocalSpace() {
    SpaceBrowserService* service = GetSpaceService();
    const std::vector<std::string> before = service->registry()->GetSpaceIds();
    service->CreateLocalSpace();
    std::string created_id;
    const bool ready = base::test::RunUntil([&] {
      for (const std::string& id : service->registry()->GetSpaceIds()) {
        if (id.starts_with("local-") &&
            std::ranges::find(before, id) == before.end() &&
            service->registry()->GetBrowserWindow(id) &&
            service->registry()->GetProfile(id)) {
          created_id = id;
          return true;
        }
      }
      return false;
    });
    return ready ? created_id : std::string();
  }

  BrowserWindowInterface* WindowOf(const std::string& space_id) {
    return GetSpaceService()->registry()->GetBrowserWindow(space_id);
  }

  void Activate(BrowserWindowInterface* window) {
    window->GetWindow()->Show();
    window->GetWindow()->Activate();
    ASSERT_TRUE(
        base::test::RunUntil([&] { return window->GetWindow()->IsActive(); }));
  }

  // Appends a background tab titled `title` (letters only, so the data URL
  // needs no escaping) and waits for the title to be reported.
  content::WebContents* AddBackgroundTab(BrowserWindowInterface* window,
                                         const std::string& title) {
    auto contents = content::WebContents::Create(
        content::WebContents::CreateParams(window->GetProfile()));
    content::WebContents* raw = contents.get();
    window->GetTabStripModel()->AppendWebContents(std::move(contents),
                                                  /*foreground=*/false);
    const GURL url("data:text/html,<title>" + title + "</title>" + title);
    EXPECT_TRUE(content::NavigateToURL(raw, url));
    const std::u16string expected(title.begin(), title.end());
    EXPECT_TRUE(
        base::test::RunUntil([&] { return raw->GetTitle() == expected; }));
    return raw;
  }

  // Starts a bar through IDC_NEW_TAB and waits for its bubble.
  void OpenBarWithCommand(BrowserWindowInterface* window) {
    ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));
    ASSERT_NE(GetBar(window), nullptr);
    ASSERT_TRUE(GetBar(window)->IsShowing());
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return FindBarWidget(window) != nullptr; }));
  }

  // Sends one query as the page would, with a fresh test query id, and returns
  // the snapshot it published synchronously.
  std::optional<CommandBarSnapshot> RunQuery(CommandBarService* service,
                                             SnapshotRecorder& recorder,
                                             std::string_view text) {
    const size_t before = recorder.snapshots().size();
    if (!service->Query(service->show_id(), next_query_id_++, text) ||
        recorder.snapshots().size() <= before) {
      return std::nullopt;
    }
    return recorder.snapshots()[before];
  }

  // The recorder holds the service weakly, so it is safe if the window (and
  // with it the service) is closed first.
  std::unique_ptr<SnapshotRecorder> Record(CommandBarService* service) {
    return std::make_unique<SnapshotRecorder>(service);
  }

  // Binds `window`'s local Space to a product Space at `generation`.
  bool Pair(BrowserWindowInterface* window,
            const std::string& product_space_id,
            uint64_t generation) {
    return GetSpaceService()->BindProductSpaceForWindow(
        window, product_space_id, "command-bar-test-channel", generation);
  }

  uint64_t next_query_id_ = kFirstTestQueryId;

 private:
  base::test::ScopedFeatureList feature_list_;
};

// ---------------------------------------------------------------------------
// Opening the bar.

// IDC_NEW_TAB is the command Cmd+T dispatches. With the flag on, in a Space
// window, it opens the bar instead of creating a tab, and a repeat does not
// open a second bar.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       NewTabCommandOpensBarInsteadOfBlankTab) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);
  TabStripModel* tabs = window->GetTabStripModel();
  content::WebContents* active_before = tabs->GetActiveWebContents();
  ASSERT_NE(active_before, nullptr);
  const int tab_count_before = tabs->count();
  EXPECT_EQ(0, CountBarWidgets(window));

  OpenBarWithCommand(window);
  CommandBarService* bar = GetBar(window);
  const uint64_t first_show_id = bar->show_id();

  // No blank tab was created and the active tab did not change.
  EXPECT_EQ(tab_count_before, tabs->count());
  EXPECT_EQ(active_before, tabs->GetActiveWebContents());
  EXPECT_EQ(1, CountBarWidgets(window));

  // Accessible name and role are set explicitly, not the stock empty title and
  // alert-dialog role. Views AX only: this says nothing about VoiceOver.
  ::views::Widget* widget = FindBarWidget(window);
  ASSERT_NE(widget, nullptr);
  EXPECT_EQ(l10n_util::GetStringUTF16(IDS_CLOUD_CHROME_COMMAND_BAR_TITLE),
            widget->widget_delegate()->GetAccessibleWindowTitle());
  EXPECT_EQ(ax::mojom::Role::kDialog,
            widget->widget_delegate()->GetAccessibleWindowRole());

  // A repeat (key repeat does not stop at the OS on Linux) focuses the open
  // bar. It does not start a new show and does not open a second bubble.
  ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));
  EXPECT_TRUE(bar->IsShowing());
  EXPECT_EQ(first_show_id, bar->show_id());
  EXPECT_EQ(1, CountBarWidgets(window));
  EXPECT_EQ(tab_count_before, tabs->count());

  bar->Hide();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window) == nullptr; }));
  CloseBrowserSynchronously(window);
  GetSpaceService()->RemoveLocalSpace(space_id);
}

// The bubble is created hidden and not preloaded; it is shown only when the
// page calls PageHandler.ShowUI() after its first frame. A bar whose widget
// exists but is never shown swallows Cmd+T with nothing on screen, so this
// asserts the widget actually becomes visible, not just that it exists.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       BarWidgetBecomesVisibleOncePageAsksToBeShown) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);

  OpenBarWithCommand(window);
  ASSERT_TRUE(base::test::RunUntil([&] {
    ::views::Widget* widget = FindBarWidget(window);
    return widget && widget->IsVisible();
  })) << "the page never asked to be shown, or the host never showed it";

  GetBar(window)->Hide();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window) == nullptr; }));
  CloseBrowserSynchronously(window);
  GetSpaceService()->RemoveLocalSpace(space_id);
}

// Dismissing the bar and pressing Cmd+T again in the same turn, before the
// dismissed bubble's native close has finished, used to leave the service
// believing a bar was open with no bubble: every later command was swallowed.
// Either a fresh bar appears or the stock new tab is created; the service and
// the screen must never disagree once things settle.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       ReopeningWhileTheDismissedBubbleCloseIsPendingNeverLeavesADeadBar) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);
  TabStripModel* tabs = window->GetTabStripModel();
  const int tab_count_before = tabs->count();

  OpenBarWithCommand(window);
  CommandBarService* bar = GetBar(window);
  ::views::Widget* first = FindBarWidget(window);
  ASSERT_NE(first, nullptr);

  // Dismiss like a blur does, then reopen before any task runs.
  first->CloseWithReason(::views::Widget::ClosedReason::kLostFocus);
  ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));

  // Let the old bubble finish closing and any new one settle.
  SpinFor(base::Milliseconds(500));
  const bool bar_open = bar->IsShowing();
  ::views::Widget* now = FindBarWidget(window);
  if (bar_open) {
    ASSERT_NE(now, nullptr) << "the service shows a bar nobody can see";
    EXPECT_NE(now, first);
    EXPECT_EQ(tab_count_before, tabs->count());
    bar->Hide();
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return FindBarWidget(window) == nullptr; }));
  } else {
    EXPECT_EQ(nullptr, now);
    EXPECT_EQ(tab_count_before + 1, tabs->count())
        << "the command was swallowed: no bar and no stock tab";
  }

  // Whatever happened, the next command works.
  const int count_now = tabs->count();
  ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));
  EXPECT_TRUE(bar->IsShowing() || tabs->count() == count_now + 1);
  if (bar->IsShowing()) {
    bar->Hide();
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return FindBarWidget(window) == nullptr; }));
  }
  CloseBrowserSynchronously(window);
  GetSpaceService()->RemoveLocalSpace(space_id);
}

// The "+" buttons invoke kActionNewTab; it must open the same bar.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest, PlusButtonActionOpensBar) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);
  TabStripModel* tabs = window->GetTabStripModel();
  const int tab_count_before = tabs->count();
  ASSERT_NE(GetBar(window), nullptr);

  InvokeNewTabAction(window);
  ASSERT_TRUE(GetBar(window)->IsShowing());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window) != nullptr; }));
  EXPECT_EQ(tab_count_before, tabs->count());
  EXPECT_EQ(1, CountBarWidgets(window));

  GetBar(window)->Hide();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window) == nullptr; }));
  CloseBrowserSynchronously(window);
  GetSpaceService()->RemoveLocalSpace(space_id);
}

// ---------------------------------------------------------------------------
// Filtering and Enter.

IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest, QueryFiltersRows) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);
  AddBackgroundTab(window, "AlphaDocs");
  AddBackgroundTab(window, "BetaNotes");

  OpenBarWithCommand(window);
  CommandBarService* bar = GetBar(window);
  auto recorder = Record(bar);

  // An empty query lists both open tabs and the Space actions.
  std::optional<CommandBarSnapshot> all = RunQuery(bar, *recorder, "");
  ASSERT_TRUE(all.has_value());
  EXPECT_EQ(CommandBarScope::kCurrentSpace, all->scope);
  EXPECT_NE(FindRow(*all, CommandBarItemKind::kOpenTab, "AlphaDocs"), nullptr);
  EXPECT_NE(FindRow(*all, CommandBarItemKind::kOpenTab, "BetaNotes"), nullptr);
  EXPECT_NE(FindRow(*all, CommandBarItemKind::kSpaceNewLocal,
                    "New local Space"),
            nullptr);

  // Matching is case-insensitive on title and URL and narrows the tab rows.
  std::optional<CommandBarSnapshot> alpha = RunQuery(bar, *recorder, "alpha");
  ASSERT_TRUE(alpha.has_value());
  EXPECT_NE(FindRow(*alpha, CommandBarItemKind::kOpenTab, "AlphaDocs"),
            nullptr);
  EXPECT_EQ(FindRow(*alpha, CommandBarItemKind::kOpenTab, "BetaNotes"),
            nullptr);

  std::optional<CommandBarSnapshot> beta = RunQuery(bar, *recorder, "BETANOTES");
  ASSERT_TRUE(beta.has_value());
  EXPECT_EQ(FindRow(*beta, CommandBarItemKind::kOpenTab, "AlphaDocs"), nullptr);
  EXPECT_NE(FindRow(*beta, CommandBarItemKind::kOpenTab, "BetaNotes"), nullptr);

  // Space actions are filtered by the same query.
  std::optional<CommandBarSnapshot> action =
      RunQuery(bar, *recorder, "new local");
  ASSERT_TRUE(action.has_value());
  EXPECT_NE(FindRow(*action, CommandBarItemKind::kSpaceNewLocal,
                    "New local Space"),
            nullptr);
  EXPECT_TRUE(RowsOfKind(*action, CommandBarItemKind::kOpenTab).empty());

  // A query nothing matches leaves no open-tab row. (Autocomplete suggestion
  // rows may arrive later and are not open tabs.)
  std::optional<CommandBarSnapshot> none =
      RunQuery(bar, *recorder, "zzqqxxnomatch");
  ASSERT_TRUE(none.has_value());
  EXPECT_TRUE(RowsOfKind(*none, CommandBarItemKind::kOpenTab).empty());
  EXPECT_TRUE(RowsOfKind(*none, CommandBarItemKind::kSpaceNewLocal).empty());

  // A superseded query is dropped, not republished.
  const size_t published = recorder->snapshots().size();
  EXPECT_FALSE(bar->Query(bar->show_id(), kFirstTestQueryId, "alpha"));
  EXPECT_EQ(published, recorder->snapshots().size());

  recorder->Stop();
  bar->Hide();
  CloseBrowserSynchronously(window);
  GetSpaceService()->RemoveLocalSpace(space_id);
}

// Enter on a filtered open-tab row switches to that tab and closes the bar.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest, EnterOnOpenTabRowSwitchesToTab) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);
  TabStripModel* tabs = window->GetTabStripModel();
  content::WebContents* original = tabs->GetActiveWebContents();
  ASSERT_NE(original, nullptr);
  content::WebContents* alpha = AddBackgroundTab(window, "AlphaDocs");
  AddBackgroundTab(window, "BetaNotes");
  ASSERT_EQ(original, tabs->GetActiveWebContents());
  const int tab_count_before = tabs->count();

  OpenBarWithCommand(window);
  CommandBarService* bar = GetBar(window);
  auto recorder = Record(bar);
  std::optional<CommandBarSnapshot> snapshot =
      RunQuery(bar, *recorder, "alpha");
  ASSERT_TRUE(snapshot.has_value());
  const CommandBarItem* row =
      FindRow(*snapshot, CommandBarItemKind::kOpenTab, "AlphaDocs");
  ASSERT_NE(row, nullptr);
  EXPECT_TRUE(row->enabled);
  // The first open-tab row for the query is the one Enter would run.
  EXPECT_EQ(row, FindFirstRow(*snapshot, CommandBarItemKind::kOpenTab));

  const uint64_t show_id = bar->show_id();
  const CommandBarService::ExecuteResult result =
      bar->Execute(show_id, row->id);
  EXPECT_EQ(CommandBarErrorCode::kOk, result.error);

  EXPECT_EQ(alpha, tabs->GetActiveWebContents());
  EXPECT_EQ(tab_count_before, tabs->count());
  EXPECT_FALSE(bar->IsShowing());
  EXPECT_GE(recorder->resets(), 1);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window) == nullptr; }));

  // The token was spent with the show: replaying it is rejected and changes
  // nothing.
  EXPECT_EQ(CommandBarErrorCode::kInvalidItem,
            bar->Execute(show_id, row->id).error);
  EXPECT_EQ(alpha, tabs->GetActiveWebContents());

  recorder->Stop();
  CloseBrowserSynchronously(window);
  GetSpaceService()->RemoveLocalSpace(space_id);
}

// Esc dismisses the bar and focus returns to the view that had it. Esc is
// delivered to the bar's WebContents through the renderer-host keyboard path,
// where WebUIContentsWrapper pre-handles it as it would a physical key.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest, EscapeClosesBarAndRestoresFocus) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);
  TabStripModel* tabs = window->GetTabStripModel();
  const int tab_count_before = tabs->count();

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(window);
  ASSERT_NE(browser_view, nullptr);
  // The new Spaces layout does not install the Space selector rail (Spaces are
  // reached from the toolbar button, the overview, Alt+S and the command bar),
  // so there is no sidebar Space button to focus. Use the omnibox instead: a
  // real, always-present focus target, and the view that has focus when a user
  // presses Cmd+T while typing. Esc must still return focus to it.
  LocationBarView* location_bar = browser_view->GetLocationBarView();
  ASSERT_NE(location_bar, nullptr);
  ::views::View* focus_target = location_bar->omnibox_view();
  ASSERT_NE(focus_target, nullptr);
  RunScheduledLayouts();
  ::views::FocusManager* focus_manager =
      focus_target->GetWidget()->GetFocusManager();
  ASSERT_NE(focus_manager, nullptr);
  focus_target->RequestFocus();
  ASSERT_EQ(focus_target, focus_manager->GetFocusedView());

  OpenBarWithCommand(window);
  CommandBarService* bar = GetBar(window);
  auto recorder = Record(bar);
  ::views::Widget* bar_widget = FindBarWidget(window);
  ASSERT_NE(bar_widget, nullptr);
  // The bubble takes activation; the browser widget's focus is stored. Without
  // this the restore below would be vacuous.
  EXPECT_TRUE(
      base::test::RunUntil([&] { return bar_widget->IsActive(); }));
  const uint64_t show_id = bar->show_id();

  content::WebContents* bar_contents = FindWebContents(bar_widget->GetRootView());
  ASSERT_NE(bar_contents, nullptr);
  ASSERT_TRUE(content::WaitForLoadStop(bar_contents));
  // Wait until the bar's page has focus and has answered a script round trip
  // before pressing Esc. A key sent right after the bubble appears could be
  // dropped before the bar's input path was live (about two runs in five on
  // Linux); a user sees the bar first, and a second Esc closes it.
  ASSERT_TRUE(base::test::RunUntil([&] {
    content::RenderWidgetHostView* view =
        bar_contents->GetRenderWidgetHostView();
    return view && view->HasFocus();
  }));
  ASSERT_TRUE(content::ExecJs(bar_contents, "true"));
  content::SimulateKeyPress(bar_contents, ui::DomKey::ESCAPE,
                            ui::DomCode::ESCAPE, ui::VKEY_ESCAPE,
                            /*control=*/false, /*shift=*/false, /*alt=*/false,
                            /*command=*/false);

  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window) == nullptr; }));
  EXPECT_FALSE(bar->IsShowing());
  // The service reset its session: the show id moved on and the page was told.
  EXPECT_NE(show_id, bar->show_id());
  EXPECT_GE(recorder->resets(), 1);
  EXPECT_EQ(tab_count_before, tabs->count());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return focus_manager->GetFocusedView() == focus_target; }));
  EXPECT_TRUE(window->GetWindow()->IsActive());

  recorder->Stop();
  CloseBrowserSynchronously(window);
  GetSpaceService()->RemoveLocalSpace(space_id);
}

// ---------------------------------------------------------------------------
// Stock NewTab fallback.

IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest, IncognitoWindowKeepsStockNewTab) {
  BrowserWindowInterface* incognito = CreateIncognitoBrowser();
  ASSERT_NE(incognito, nullptr);
  ASSERT_TRUE(incognito->GetProfile()->IsOffTheRecord());
  // No bar exists for an off-the-record window.
  EXPECT_EQ(nullptr, GetBar(incognito));
  TabStripModel* tabs = incognito->GetTabStripModel();
  const int tab_count_before = tabs->count();

  ASSERT_TRUE(chrome::ExecuteCommand(incognito, IDC_NEW_TAB));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return tabs->count() == tab_count_before + 1; }));
  EXPECT_EQ(0, CountBarWidgets(incognito));

  InvokeNewTabAction(incognito);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return tabs->count() == tab_count_before + 2; }));
  EXPECT_EQ(0, CountBarWidgets(incognito));
}

// SP-05 (spaces layout spec decision 1): a second Space window in one profile
// is a Space of its own. Its bar resolves its own Space id (not the local
// Space's), and the bar opens there like in any other Space window.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       SecondWindowInAProfileGetsItsOwnBarSpace) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* local_window = WindowOf(space_id);
  ASSERT_NE(local_window, nullptr);

  base::test::TestFuture<BrowserWindowInterface*> created;
  GetSpaceService()->window_switcher()->CreateSpace(
      local_window->GetProfile(), created.GetCallback());
  BrowserWindowInterface* second_window = created.Get();
  ASSERT_NE(second_window, nullptr);
  std::optional<std::string> second_space_id;
  ASSERT_TRUE(base::test::RunUntil([&] {
    second_space_id =
        GetSpaceService()->registry()->GetSpaceForBrowserWindow(second_window);
    return second_space_id.has_value();
  }));
  EXPECT_NE(space_id, *second_space_id);
  EXPECT_EQ(std::optional<std::string>(space_id),
            GetSpaceService()->registry()->GetSpaceForBrowserWindow(
                local_window));

  Activate(second_window);
  OpenBarWithCommand(second_window);
  EXPECT_TRUE(GetBar(second_window)->IsShowing());
  EXPECT_EQ(1, CountBarWidgets(second_window));
  GetBar(second_window)->Hide();
}

IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest, EditAndPreviewLocalRoute) {
  ASSERT_FALSE(CreateLocalSpace().empty());
  const std::string last = CreateLocalSpace();
  auto* window = WindowOf(last);
  ASSERT_TRUE(window);
  Activate(window);
  OpenBarWithCommand(window);
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto* widget = FindBarWidget(window);
    auto* contents = widget ? FindWebContents(widget->GetRootView()) : nullptr;
    auto* view = contents ? contents->GetRenderWidgetHostView() : nullptr;
    return view && view->HasFocus() && !contents->IsLoading();
  }));
  auto* page = FindWebContents(FindBarWidget(window)->GetRootView());
  ASSERT_TRUE(content::ExecJs(page, R"JS(
    (async () => {
      const byId = id => document.getElementById(id);
      const wait = async (check, name) => {
        for (let i = 0; i < 200; ++i) {
          if (check()) return;
          await new Promise(resolve => setTimeout(resolve, 20));
        }
        throw new Error(name);
      };
      await wait(() => byId('results').children.length, 'initial snapshot');
      byId('edit-routes').click();
      if (!byId('destination').options.length) throw new Error('no Space');
      byId('domain').value = 'example.com';
      byId('children').checked = true;
      byId('save').click();
      if (byId('feedback').textContent !== 'Saved') throw new Error('save');
      const control = label => Array.from(byId('rules').querySelectorAll('button'))
          .find(button => button.textContent === label).click();
      control('Disable');
      control('Enable');
      control('Edit');
      byId('domain').value = 'docs.example.com';
      byId('save').click();
      byId('done').click();
      const input = byId('query');
      input.value = 'https://a.docs.example.com/path?q=1#heading';
      input.dispatchEvent(new Event('input'));
      await wait(() => !byId('preview').hidden, 'rule preview');
      if (!byId('preview').textContent.includes('Open in ')) {
        throw new Error('destination unavailable');
      }
      if (input.getAttribute('aria-activedescendant')) {
        throw new Error('cross-profile result was implicitly selected');
      }
      byId('edit-routes').click();
      control('Remove');
      byId('done').click();
      await wait(() => byId('preview').hidden, 'rule removed');
    })();
  )JS"));
  GetBar(window)->Hide();
}

IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest, RouteOpensOnlyInChosenProfile) {
  const std::string a = CreateLocalSpace();
  const std::string b = CreateLocalSpace();
  auto* from = WindowOf(a);
  auto* to = WindowOf(b);
  ASSERT_TRUE(from);
  ASSERT_TRUE(to);
  ASSERT_NE(from->GetProfile(), to->GetProfile());
  Activate(from);
  auto* source = from->GetTabStripModel()->GetActiveWebContents();
  const int count = to->GetTabStripModel()->count();
  OpenBarWithCommand(from);
  auto* bar = GetBar(from);
  auto recorder = Record(bar);
  const auto empty = RunQuery(bar, *recorder, "");
  ASSERT_TRUE(empty);
  std::string key;
  for (const auto& item : empty->items) {
    if (item.kind == CommandBarItemKind::kSpaceSwitch && item.space_id == b) {
      key = item.route_key;
    }
  }
  ASSERT_FALSE(key.empty());
  const GURL address("https://docs.example/page?q=exact#section");
  const auto rows = RunQuery(bar, *recorder, address.spec());
  ASSERT_TRUE(rows);
  std::string token;
  for (const auto& item : rows->items) {
    if (item.kind == CommandBarItemKind::kSuggestionUrl &&
        item.route_key == key) {
      token = item.id;
    }
  }
  ASSERT_FALSE(token.empty());
  ASSERT_EQ(CommandBarErrorCode::kOk, bar->Execute(bar->show_id(), token).error);
  EXPECT_EQ(source, from->GetTabStripModel()->GetActiveWebContents());
  EXPECT_EQ(count + 1, to->GetTabStripModel()->count());
  auto* opened = to->GetTabStripModel()->GetActiveWebContents();
  ASSERT_TRUE(opened);
  EXPECT_EQ(to->GetProfile(), opened->GetBrowserContext());
  EXPECT_EQ(address, opened->GetVisibleURL());
}

// Same entry points, flag off: stock NewTab, no bar model at all.
class CommandBarFlagOffBrowserTest : public InProcessBrowserTest {
 public:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }
  CommandBarFlagOffBrowserTest() {
    feature_list_.InitAndDisableFeature(kCloudChromeCommandBar);
  }

 protected:
  base::test::ScopedFeatureList feature_list_;
};

IN_PROC_BROWSER_TEST_F(CommandBarFlagOffBrowserTest, StockNewTabWhenFlagOff) {
  ASSERT_FALSE(base::FeatureList::IsEnabled(kCloudChromeCommandBar));
  SpaceBrowserService* service = GetSpaceService();
  ASSERT_NE(service, nullptr);
  const std::vector<std::string> before = service->registry()->GetSpaceIds();
  service->CreateLocalSpace();
  std::string space_id;
  ASSERT_TRUE(base::test::RunUntil([&] {
    for (const std::string& id : service->registry()->GetSpaceIds()) {
      if (id.starts_with("local-") &&
          std::ranges::find(before, id) == before.end() &&
          service->registry()->GetBrowserWindow(id)) {
        space_id = id;
        return true;
      }
    }
    return false;
  }));
  BrowserWindowInterface* window =
      service->registry()->GetBrowserWindow(space_id);
  ASSERT_NE(window, nullptr);
  window->GetWindow()->Show();
  ASSERT_TRUE(
      base::test::RunUntil([&] { return window->GetWindow()->IsActive(); }));

  // The model does not exist, so nothing can open a bar.
  EXPECT_EQ(nullptr, GetBar(window));
  TabStripModel* tabs = window->GetTabStripModel();
  const int tab_count_before = tabs->count();

  ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return tabs->count() == tab_count_before + 1; }));
  EXPECT_EQ(0, CountBarWidgets(window));

  InvokeNewTabAction(window);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return tabs->count() == tab_count_before + 2; }));
  EXPECT_EQ(0, CountBarWidgets(window));

  CloseBrowserSynchronously(window);
  service->RemoveLocalSpace(space_id);
}

// ---------------------------------------------------------------------------
// Lease rejection paths [P1]. The bar adds its own check; it does not inherit
// one from the input gate.

// An unexpired agent lease at the binding's runtime generation owns the Space.
// The bar still opens (it does not fall back to a blank tab), explains why
// human effects are paused, and no row can run a mutating action.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       AgentOwnedSpaceBlocksMutatingActionsWithExplanation) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);
  SpaceBrowserService* service = GetSpaceService();
  ASSERT_TRUE(Pair(window, "product-space-agent-owned", /*generation=*/1));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->ApplyProductControlLease(
                window->GetProfile(), "product-space-agent-owned", "agent",
                "command-bar-test-agent", /*epoch=*/1,
                base::Time::Now() + base::Minutes(5), /*runtime_generation=*/1));
  TabStripModel* tabs = window->GetTabStripModel();
  content::WebContents* active_before = tabs->GetActiveWebContents();
  ASSERT_NE(active_before, nullptr);
  // The new tab page commits asynchronously; compare against its settled URL.
  ASSERT_TRUE(content::WaitForLoadStop(active_before));
  const GURL url_before = active_before->GetLastCommittedURL();
  const int tab_count_before = tabs->count();

  OpenBarWithCommand(window);
  CommandBarService* bar = GetBar(window);
  // Cmd+T showed the explained state, not a blank tab.
  EXPECT_EQ(tab_count_before, tabs->count());
  auto recorder = Record(bar);

  // A URL-shaped query is where a human-effect suggestion would appear.
  std::optional<CommandBarSnapshot> url_snapshot =
      RunQuery(bar, *recorder, "https://example.com/agent-owned");
  ASSERT_TRUE(url_snapshot.has_value());
  // The action rows (Take over, Sign in, ...) only match queries they name, so
  // an empty query lists them; the status row is appended unfiltered either
  // way. Both snapshots belong to the same show.
  std::optional<CommandBarSnapshot> snapshot = RunQuery(bar, *recorder, "");
  ASSERT_TRUE(snapshot.has_value());

  // The explanation row: stable code, disabled, with text for the user. It is
  // appended regardless of the query, so both snapshots carry it.
  const CommandBarItem* status =
      FindFirstRow(*url_snapshot, CommandBarItemKind::kStatus);
  ASSERT_NE(status, nullptr);
  EXPECT_FALSE(status->enabled);
  EXPECT_EQ(CommandBarDisabledReason::kAgentOwnsSpace, status->disabled_reason);
  EXPECT_EQ("AGENT_OWNS_SPACE", DisabledReasonCode(status->disabled_reason));
  EXPECT_FALSE(status->title.empty());
  EXPECT_FALSE(status->disabled_explanation.empty());
  const CommandBarItem* status_all_rows =
      FindFirstRow(*snapshot, CommandBarItemKind::kStatus);
  ASSERT_NE(status_all_rows, nullptr);
  EXPECT_EQ(status->disabled_reason, status_all_rows->disabled_reason);

  // Take over / hand back are present and disabled with their own stable code:
  // there is no native transport to run them.
  const CommandBarItem* takeover =
      FindFirstRow(*snapshot, CommandBarItemKind::kSpaceTakeover);
  ASSERT_NE(takeover, nullptr);
  EXPECT_FALSE(takeover->enabled);
  EXPECT_EQ(CommandBarDisabledReason::kTakeoverUnavailable,
            takeover->disabled_reason);
  EXPECT_FALSE(takeover->disabled_explanation.empty());
  EXPECT_NE(nullptr, FindFirstRow(*snapshot, CommandBarItemKind::kSignIn));

  // Executing every non-switching row is rejected with the row's reason and
  // has no effect.
  const uint64_t show_id = bar->show_id();
  for (const CommandBarItem& item : snapshot->items) {
    if (item.kind == CommandBarItemKind::kOpenTab ||
        item.kind == CommandBarItemKind::kSpaceSwitch ||
        item.kind == CommandBarItemKind::kSpaceNewLocal) {
      continue;
    }
    SCOPED_TRACE(item.title);
    EXPECT_FALSE(item.enabled);
    const CommandBarService::ExecuteResult result =
        bar->Execute(show_id, item.id);
    EXPECT_EQ(CommandBarErrorCode::kRowDisabled, result.error);
    EXPECT_EQ(item.disabled_reason, result.disabled_reason);
    EXPECT_TRUE(bar->IsShowing());
  }
  // Any suggestion row that did surface must be disabled for the same reason.
  // Autocomplete is asynchronous and its output is environment dependent, so
  // give it a moment and check everything published; the check is vacuous when
  // no suggestion arrived, which the test reports.
  SpinFor(base::Seconds(1));
  size_t suggestion_rows_seen = 0;
  for (const CommandBarSnapshot& published : recorder->snapshots()) {
    for (const CommandBarItem& item : published.items) {
      if (item.kind != CommandBarItemKind::kSuggestionUrl &&
          item.kind != CommandBarItemKind::kSuggestionSearch) {
        continue;
      }
      ++suggestion_rows_seen;
      EXPECT_FALSE(item.enabled) << item.title;
      EXPECT_EQ(CommandBarDisabledReason::kAgentOwnsSpace,
                item.disabled_reason)
          << item.title;
      if (published.show_id == show_id) {
        const CommandBarService::ExecuteResult result =
            bar->Execute(show_id, item.id);
        EXPECT_NE(CommandBarErrorCode::kOk, result.error) << item.title;
      }
    }
  }
  RecordProperty("suggestion_rows_seen",
                 static_cast<int>(suggestion_rows_seen));

  // Nothing changed: no new tab, no navigation, the lease is still the
  // agent's at epoch 1 (the bar never edits the lease registry).
  EXPECT_EQ(tab_count_before, tabs->count());
  EXPECT_EQ(active_before, tabs->GetActiveWebContents());
  EXPECT_EQ(url_before, active_before->GetLastCommittedURL());
  std::optional<SpaceControlLeaseRegistry::Lease> lease =
      service->control_leases()->GetLease(space_id);
  ASSERT_TRUE(lease.has_value());
  EXPECT_EQ(SpaceControlLeaseRegistry::Holder::kAgent, lease->holder);
  EXPECT_EQ(1u, lease->epoch);

  recorder->Stop();
  bar->Hide();
  CloseBrowserSynchronously(window);
  service->RemoveLocalSpace(space_id);
}

// An unexpired lease whose runtime generation differs from the binding's (a
// re-bind that kept the old lease) is RUNTIME_REPLACED, not allowed.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       StaleRuntimeGenerationLeaseBlocksWithExplanation) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);
  SpaceBrowserService* service = GetSpaceService();
  ASSERT_TRUE(Pair(window, "product-space-stale-generation", /*generation=*/1));
  // A human lease for generation 2, while the binding is at generation 1.
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->control_leases()->ApplyAuthoritativeLease({
                .space_id = space_id,
                .holder = SpaceControlLeaseRegistry::Holder::kHuman,
                .principal_id = "command-bar-test-human",
                .epoch = 1,
                .expires_at = base::Time::Now() + base::Minutes(5),
                .runtime_generation = 2,
            }));
  const int tab_count_before = window->GetTabStripModel()->count();

  OpenBarWithCommand(window);
  CommandBarService* bar = GetBar(window);
  EXPECT_EQ(tab_count_before, window->GetTabStripModel()->count());
  auto recorder = Record(bar);
  std::optional<CommandBarSnapshot> snapshot = RunQuery(bar, *recorder, "");
  ASSERT_TRUE(snapshot.has_value());

  const CommandBarItem* status =
      FindFirstRow(*snapshot, CommandBarItemKind::kStatus);
  ASSERT_NE(status, nullptr);
  EXPECT_FALSE(status->enabled);
  EXPECT_EQ(CommandBarDisabledReason::kRuntimeReplaced,
            status->disabled_reason);
  EXPECT_EQ("RUNTIME_REPLACED", DisabledReasonCode(status->disabled_reason));
  EXPECT_FALSE(status->disabled_explanation.empty());
  const CommandBarService::ExecuteResult result =
      bar->Execute(bar->show_id(), status->id);
  EXPECT_EQ(CommandBarErrorCode::kRowDisabled, result.error);
  EXPECT_EQ(CommandBarDisabledReason::kRuntimeReplaced, result.disabled_reason);
  EXPECT_EQ(tab_count_before, window->GetTabStripModel()->count());

  recorder->Stop();
  bar->Hide();
  CloseBrowserSynchronously(window);
  service->RemoveLocalSpace(space_id);
}

// Control: a human lease at the binding's generation shows no blocked state, so
// the rejections above are caused by the lease and not by pairing alone.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       HumanOwnedSpaceShowsNoBlockedState) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);
  SpaceBrowserService* service = GetSpaceService();
  ASSERT_TRUE(Pair(window, "product-space-human-owned", /*generation=*/1));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->ApplyProductControlLease(
                window->GetProfile(), "product-space-human-owned", "human",
                "command-bar-test-human", /*epoch=*/2,
                base::Time::Now() + base::Minutes(5), /*runtime_generation=*/1));

  OpenBarWithCommand(window);
  CommandBarService* bar = GetBar(window);
  auto recorder = Record(bar);
  std::optional<CommandBarSnapshot> snapshot = RunQuery(bar, *recorder, "");
  ASSERT_TRUE(snapshot.has_value());
  // No LEASE status row: a human lease at the binding's generation is not a
  // blocked state. The cloud-rows placeholder (on by default since QA-03) is
  // the only status row here, and it reports cloud tabs as unavailable, not a
  // lease block. This keeps the control meaningful: the agent/stale cases
  // above prove the lease is what produces their status rows.
  for (const CommandBarItem* status :
       RowsOfKind(*snapshot, CommandBarItemKind::kStatus)) {
    EXPECT_NE(CommandBarDisabledReason::kAgentOwnsSpace,
              status->disabled_reason);
    EXPECT_NE(CommandBarDisabledReason::kRuntimeReplaced,
              status->disabled_reason);
    EXPECT_NE(CommandBarDisabledReason::kLeaseExpired,
              status->disabled_reason);
  }
  // A paired Space under a human lease offers Hand back, still disabled.
  const CommandBarItem* handback =
      FindFirstRow(*snapshot, CommandBarItemKind::kSpaceHandback);
  ASSERT_NE(handback, nullptr);
  EXPECT_FALSE(handback->enabled);
  EXPECT_EQ(CommandBarDisabledReason::kTakeoverUnavailable,
            handback->disabled_reason);

  recorder->Stop();
  bar->Hide();
  CloseBrowserSynchronously(window);
  service->RemoveLocalSpace(space_id);
}

// ---------------------------------------------------------------------------
// Space isolation.

// Space B's tab titles and URLs never reach Space A's bar by default, scope is
// not widened by anything but the explicit toggle, and nothing is remembered
// across a reopen.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       OtherSpacesTabsNeverAppearByDefault) {
  const std::string space_a = CreateLocalSpace();
  ASSERT_FALSE(space_a.empty());
  const std::string space_b = CreateLocalSpace();
  ASSERT_FALSE(space_b.empty());
  BrowserWindowInterface* window_a = WindowOf(space_a);
  BrowserWindowInterface* window_b = WindowOf(space_b);
  ASSERT_NE(window_a, nullptr);
  ASSERT_NE(window_b, nullptr);
  AddBackgroundTab(window_b, "GammaSecret");
  AddBackgroundTab(window_a, "AlphaDocs");
  Activate(window_a);

  OpenBarWithCommand(window_a);
  CommandBarService* bar = GetBar(window_a);
  auto recorder = Record(bar);
  EXPECT_EQ(CommandBarScope::kCurrentSpace, bar->scope());

  for (std::string_view text : {"", "gamma", "secret", "GammaSecret", "data:"}) {
    SCOPED_TRACE(std::string(text));
    std::optional<CommandBarSnapshot> snapshot =
        RunQuery(bar, *recorder, text);
    ASSERT_TRUE(snapshot.has_value());
    EXPECT_EQ(CommandBarScope::kCurrentSpace, snapshot->scope);
    // Nothing the page receives mentions B's tab, in any field of any row.
    EXPECT_FALSE(SnapshotMentions(*snapshot, "GammaSecret"));
    EXPECT_FALSE(SnapshotMentions(*snapshot, "gammasecret"));
    // Every open-tab row is a tab of A.
    for (const CommandBarItem* row :
         RowsOfKind(*snapshot, CommandBarItemKind::kOpenTab)) {
      EXPECT_NE(row->title, "GammaSecret");
    }
  }
  // A's own tab is there, so the checks above are not vacuous.
  std::optional<CommandBarSnapshot> own = RunQuery(bar, *recorder, "alpha");
  ASSERT_TRUE(own.has_value());
  EXPECT_NE(FindRow(*own, CommandBarItemKind::kOpenTab, "AlphaDocs"), nullptr);

  // Space B is reachable only as a name-only "Switch to Space" row.
  std::optional<CommandBarSnapshot> all = RunQuery(bar, *recorder, "");
  ASSERT_TRUE(all.has_value());
  EXPECT_FALSE(RowsOfKind(*all, CommandBarItemKind::kSpaceSwitch).empty());
  for (const CommandBarItem* row :
       RowsOfKind(*all, CommandBarItemKind::kSpaceSwitch)) {
    EXPECT_TRUE(row->url.empty());
    EXPECT_FALSE(RowMentions(*row, "GammaSecret"));
  }

  // Nothing above (queries, the "Switch to Space" rows) widened the scope. Only
  // the explicit toggle does (AllSpacesTabsAppearOnlyAfterTheExplicitToggle);
  // a toggle request from a stale show is refused.
  EXPECT_EQ(CommandBarScope::kCurrentSpace, bar->scope());
  EXPECT_EQ(CommandBarErrorCode::kScopeUnavailable,
            bar->SetScope(bar->show_id() + 1, CommandBarScope::kAllSpaces));
  EXPECT_EQ(CommandBarScope::kCurrentSpace, bar->scope());

  // Close and reopen: a new show, scope off, and still no tab of B.
  const uint64_t first_show_id = bar->show_id();
  recorder->Stop();
  recorder.reset();
  bar->Hide();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window_a) == nullptr; }));
  OpenBarWithCommand(window_a);
  EXPECT_NE(first_show_id, bar->show_id());
  EXPECT_EQ(CommandBarScope::kCurrentSpace, bar->scope());
  auto second = Record(bar);
  std::optional<CommandBarSnapshot> reopened = RunQuery(bar, *second, "gamma");
  ASSERT_TRUE(reopened.has_value());
  EXPECT_EQ(CommandBarScope::kCurrentSpace, reopened->scope);
  EXPECT_FALSE(SnapshotMentions(*reopened, "GammaSecret"));

  second->Stop();
  bar->Hide();
  CloseBrowserSynchronously(window_b);
  CloseBrowserSynchronously(window_a);
  GetSpaceService()->RemoveLocalSpace(space_b);
  GetSpaceService()->RemoveLocalSpace(space_a);
}

// Step 1 never calls SpaceBrowserService::ActivateSpace when switching to a
// tab. ActivateSpace is not virtual, so its absence is observed through its
// effect: it shows and activates the target Space's window, even a hidden one.
// B's window is hidden here, so any call would make it visible.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       SwitchingToATabDoesNotActivateAnotherSpace) {
  const std::string space_a = CreateLocalSpace();
  ASSERT_FALSE(space_a.empty());
  const std::string space_b = CreateLocalSpace();
  ASSERT_FALSE(space_b.empty());
  BrowserWindowInterface* window_a = WindowOf(space_a);
  BrowserWindowInterface* window_b = WindowOf(space_b);
  ASSERT_NE(window_a, nullptr);
  ASSERT_NE(window_b, nullptr);
  TabStripModel* tabs_a = window_a->GetTabStripModel();
  content::WebContents* alpha = AddBackgroundTab(window_a, "AlphaDocs");
  AddBackgroundTab(window_b, "GammaSecret");
  window_b->GetWindow()->Hide();
  ASSERT_FALSE(window_b->GetWindow()->IsVisible());
  Activate(window_a);
  ASSERT_NE(alpha, tabs_a->GetActiveWebContents());
  const int window_count_before = static_cast<int>(
      GetSpaceService()->registry()->GetSpaceIds().size());

  OpenBarWithCommand(window_a);
  CommandBarService* bar = GetBar(window_a);
  auto recorder = Record(bar);
  std::optional<CommandBarSnapshot> snapshot =
      RunQuery(bar, *recorder, "alpha");
  ASSERT_TRUE(snapshot.has_value());
  const CommandBarItem* row =
      FindRow(*snapshot, CommandBarItemKind::kOpenTab, "AlphaDocs");
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(CommandBarErrorCode::kOk,
            bar->Execute(bar->show_id(), row->id).error);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window_a) == nullptr; }));
  SpinFor(base::Milliseconds(500));

  EXPECT_EQ(alpha, tabs_a->GetActiveWebContents());
  EXPECT_TRUE(window_a->GetWindow()->IsActive());
  // B was neither shown nor activated, and no Space or window was created.
  EXPECT_FALSE(window_b->GetWindow()->IsVisible());
  EXPECT_FALSE(window_b->GetWindow()->IsActive());
  EXPECT_EQ(window_b, WindowOf(space_b));
  EXPECT_EQ(window_a, WindowOf(space_a));
  EXPECT_EQ(window_count_before,
            static_cast<int>(
                GetSpaceService()->registry()->GetSpaceIds().size()));

  recorder->Stop();
  CloseBrowserSynchronously(window_b);
  CloseBrowserSynchronously(window_a);
  GetSpaceService()->RemoveLocalSpace(space_b);
  GetSpaceService()->RemoveLocalSpace(space_a);
}

// ---------------------------------------------------------------------------
// All Spaces (explicit toggle, Step 3).

// Other Spaces' tabs are listed only after the explicit toggle, labelled with
// the Space's name; the toggle is off again on every open and nothing is
// persisted.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       AllSpacesTabsAppearOnlyAfterTheExplicitToggle) {
  const std::string space_a = CreateLocalSpace();
  ASSERT_FALSE(space_a.empty());
  const std::string space_b = CreateLocalSpace();
  ASSERT_FALSE(space_b.empty());
  BrowserWindowInterface* window_a = WindowOf(space_a);
  BrowserWindowInterface* window_b = WindowOf(space_b);
  ASSERT_NE(window_a, nullptr);
  ASSERT_NE(window_b, nullptr);
  AddBackgroundTab(window_b, "GammaSecret");
  AddBackgroundTab(window_a, "AlphaDocs");
  Activate(window_a);

  OpenBarWithCommand(window_a);
  CommandBarService* bar = GetBar(window_a);
  auto recorder = Record(bar);

  // Default: off, and B's tab is nowhere in what the page would receive.
  EXPECT_EQ(CommandBarScope::kCurrentSpace, bar->scope());
  std::optional<CommandBarSnapshot> before =
      RunQuery(bar, *recorder, "gamma");
  ASSERT_TRUE(before.has_value());
  EXPECT_FALSE(SnapshotMentions(*before, "GammaSecret"));
  EXPECT_TRUE(RowsOfKind(*before, CommandBarItemKind::kOtherSpaceTab).empty());

  // The explicit toggle. The republished snapshot (same query) now carries B's
  // tab with B's name; A's own tabs are unaffected.
  const size_t published = recorder->snapshots().size();
  EXPECT_EQ(CommandBarErrorCode::kOk,
            bar->SetScope(bar->show_id(), CommandBarScope::kAllSpaces));
  EXPECT_EQ(CommandBarScope::kAllSpaces, bar->scope());
  ASSERT_GT(recorder->snapshots().size(), published);
  const CommandBarSnapshot& on = recorder->snapshots().back();
  EXPECT_EQ(CommandBarScope::kAllSpaces, on.scope);
  const CommandBarItem* row =
      FindRow(on, CommandBarItemKind::kOtherSpaceTab, "GammaSecret");
  ASSERT_NE(row, nullptr);
  // The label is the display name the sidebar already shows for B.
  std::string expected_name;
  for (const auto& entry :
       GetSpaceService()->CreateSidebarController()->GetSnapshot()) {
    if (entry.space_id == space_b) {
      expected_name = entry.display_name;
    }
  }
  EXPECT_EQ(expected_name.empty() ? "Untitled Space" : expected_name,
            row->space_label);
  EXPECT_TRUE(row->enabled);
  // A's own tab is not mislabelled as another Space's.
  EXPECT_EQ(nullptr, FindRow(on, CommandBarItemKind::kOtherSpaceTab,
                             "AlphaDocs"));

  // Close and reopen: off again, and a query that names B's tab finds nothing.
  const uint64_t first_show_id = bar->show_id();
  recorder->Stop();
  recorder.reset();
  bar->Hide();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window_a) == nullptr; }));
  OpenBarWithCommand(window_a);
  EXPECT_NE(first_show_id, bar->show_id());
  EXPECT_EQ(CommandBarScope::kCurrentSpace, bar->scope());
  auto second = Record(bar);
  std::optional<CommandBarSnapshot> reopened = RunQuery(bar, *second, "gamma");
  ASSERT_TRUE(reopened.has_value());
  EXPECT_EQ(CommandBarScope::kCurrentSpace, reopened->scope);
  EXPECT_FALSE(SnapshotMentions(*reopened, "GammaSecret"));

  second->Stop();
  bar->Hide();
  CloseBrowserSynchronously(window_b);
  CloseBrowserSynchronously(window_a);
  GetSpaceService()->RemoveLocalSpace(space_b);
  GetSpaceService()->RemoveLocalSpace(space_a);
}

// Selecting another Space's tab activates that Space's own (hidden) window
// through ActivateSpace and then selects the tab inside it. The WebContents
// stays in its own profile and window.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       AllSpacesSelectionActivatesTheOtherSpacesWindowAndTab) {
  const std::string space_a = CreateLocalSpace();
  ASSERT_FALSE(space_a.empty());
  const std::string space_b = CreateLocalSpace();
  ASSERT_FALSE(space_b.empty());
  BrowserWindowInterface* window_a = WindowOf(space_a);
  BrowserWindowInterface* window_b = WindowOf(space_b);
  ASSERT_NE(window_a, nullptr);
  ASSERT_NE(window_b, nullptr);
  content::WebContents* gamma = AddBackgroundTab(window_b, "GammaSecret");
  TabStripModel* tabs_a = window_a->GetTabStripModel();
  TabStripModel* tabs_b = window_b->GetTabStripModel();
  ASSERT_NE(gamma, tabs_b->GetActiveWebContents()) << "starts in the background";
  Activate(window_a);
  // B's window is hidden, so a visible, active B window afterwards can only
  // come from ActivateSpace.
  window_b->GetWindow()->Hide();
  ASSERT_FALSE(window_b->GetWindow()->IsVisible());
  const int count_a = tabs_a->count();
  const int count_b = tabs_b->count();
  const size_t spaces_before =
      GetSpaceService()->registry()->GetSpaceIds().size();

  OpenBarWithCommand(window_a);
  CommandBarService* bar = GetBar(window_a);
  auto recorder = Record(bar);
  ASSERT_EQ(CommandBarErrorCode::kOk,
            bar->SetScope(bar->show_id(), CommandBarScope::kAllSpaces));
  std::optional<CommandBarSnapshot> snapshot =
      RunQuery(bar, *recorder, "gamma");
  ASSERT_TRUE(snapshot.has_value());
  const CommandBarItem* row =
      FindRow(*snapshot, CommandBarItemKind::kOtherSpaceTab, "GammaSecret");
  ASSERT_NE(row, nullptr);

  EXPECT_EQ(CommandBarErrorCode::kOk,
            bar->Execute(bar->show_id(), row->id).error);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window_a) == nullptr; }));

  // The target Space's window is shown and active, and its tab is selected.
  ASSERT_TRUE(base::test::RunUntil([&] {
    return window_b->GetWindow()->IsVisible() && window_b->GetWindow()->IsActive();
  }));
  EXPECT_EQ(gamma, tabs_b->GetActiveWebContents());
  EXPECT_EQ(window_b, WindowOf(space_b));
  // No window or Space was created; no tab was added or removed anywhere.
  EXPECT_EQ(spaces_before,
            GetSpaceService()->registry()->GetSpaceIds().size());
  EXPECT_EQ(count_a, tabs_a->count());
  EXPECT_EQ(count_b, tabs_b->count());
  // The toggle did not survive the selection.
  EXPECT_FALSE(bar->IsShowing());
  EXPECT_EQ(CommandBarScope::kCurrentSpace, bar->scope());

  recorder->Stop();
  CloseBrowserSynchronously(window_b);
  CloseBrowserSynchronously(window_a);
  GetSpaceService()->RemoveLocalSpace(space_b);
  GetSpaceService()->RemoveLocalSpace(space_a);
}

// Decided by the user: cross-Space activation consults the TARGET Space's
// lease. An agent-owned target's tab row is disabled AGENT_OWNS_SPACE, Execute
// is ROW_DISABLED, and nothing is activated, shown or created. (The expired
// and runtime-replaced targets are covered by unit tests only.) Written and
// compile-checked; not run.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       AllSpacesRefusesAnAgentOwnedTargetSpace) {
  const std::string space_a = CreateLocalSpace();
  ASSERT_FALSE(space_a.empty());
  const std::string space_b = CreateLocalSpace();
  ASSERT_FALSE(space_b.empty());
  BrowserWindowInterface* window_a = WindowOf(space_a);
  BrowserWindowInterface* window_b = WindowOf(space_b);
  ASSERT_NE(window_a, nullptr);
  ASSERT_NE(window_b, nullptr);
  content::WebContents* gamma = AddBackgroundTab(window_b, "GammaSecret");
  TabStripModel* tabs_b = window_b->GetTabStripModel();
  Activate(window_a);
  window_b->GetWindow()->Hide();
  ASSERT_FALSE(window_b->GetWindow()->IsVisible());

  // B is paired and an agent holds it.
  SpaceBrowserService* service = GetSpaceService();
  ASSERT_TRUE(Pair(window_b, "product-space-agent-target", /*generation=*/1));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            service->control_leases()->ApplyAuthoritativeLease({
                .space_id = space_b,
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "command-bar-test-agent",
                .epoch = 1,
                .expires_at = base::Time::Now() + base::Minutes(5),
                .runtime_generation = 1,
            }));
  const size_t spaces_before = service->registry()->GetSpaceIds().size();

  OpenBarWithCommand(window_a);
  CommandBarService* bar = GetBar(window_a);
  auto recorder = Record(bar);
  ASSERT_EQ(CommandBarErrorCode::kOk,
            bar->SetScope(bar->show_id(), CommandBarScope::kAllSpaces));
  std::optional<CommandBarSnapshot> snapshot =
      RunQuery(bar, *recorder, "gamma");
  ASSERT_TRUE(snapshot.has_value());
  const CommandBarItem* row =
      FindRow(*snapshot, CommandBarItemKind::kOtherSpaceTab, "GammaSecret");
  ASSERT_NE(row, nullptr) << "disabled rows stay listed";
  EXPECT_FALSE(row->enabled);
  EXPECT_EQ(CommandBarDisabledReason::kAgentOwnsSpace, row->disabled_reason);

  const CommandBarService::ExecuteResult refused =
      bar->Execute(bar->show_id(), row->id);
  EXPECT_EQ(CommandBarErrorCode::kRowDisabled, refused.error);
  EXPECT_EQ(CommandBarDisabledReason::kAgentOwnsSpace, refused.disabled_reason);
  EXPECT_TRUE(bar->IsShowing());
  EXPECT_FALSE(window_b->GetWindow()->IsVisible());
  EXPECT_NE(gamma, tabs_b->GetActiveWebContents());
  EXPECT_EQ(spaces_before, service->registry()->GetSpaceIds().size());

  recorder->Stop();
  bar->Hide();
  CloseBrowserSynchronously(window_b);
  CloseBrowserSynchronously(window_a);
  service->RemoveLocalSpace(space_b);
  service->RemoveLocalSpace(space_a);
}

// A tab can only be selected where it lives: no WebContents is ever inserted
// into another window or profile, before or after a cross-Space selection.
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       AllSpacesNeverInsertsWebContentsAcrossProfiles) {
  const std::string space_a = CreateLocalSpace();
  ASSERT_FALSE(space_a.empty());
  const std::string space_b = CreateLocalSpace();
  ASSERT_FALSE(space_b.empty());
  BrowserWindowInterface* window_a = WindowOf(space_a);
  BrowserWindowInterface* window_b = WindowOf(space_b);
  ASSERT_NE(window_a, nullptr);
  ASSERT_NE(window_b, nullptr);
  ASSERT_NE(window_a->GetProfile(), window_b->GetProfile());
  content::WebContents* gamma = AddBackgroundTab(window_b, "GammaSecret");
  content::WebContents* alpha = AddBackgroundTab(window_a, "AlphaDocs");
  TabStripModel* tabs_a = window_a->GetTabStripModel();
  TabStripModel* tabs_b = window_b->GetTabStripModel();
  Activate(window_a);

  // Every tab of every window belongs to its own window's profile.
  auto expect_isolated = [&] {
    for (int i = 0; i < tabs_a->count(); ++i) {
      EXPECT_EQ(window_a->GetProfile(),
                Profile::FromBrowserContext(
                    tabs_a->GetWebContentsAt(i)->GetBrowserContext()));
    }
    for (int i = 0; i < tabs_b->count(); ++i) {
      EXPECT_EQ(window_b->GetProfile(),
                Profile::FromBrowserContext(
                    tabs_b->GetWebContentsAt(i)->GetBrowserContext()));
    }
    EXPECT_EQ(TabStripModel::kNoTab, tabs_a->GetIndexOfWebContents(gamma));
    EXPECT_EQ(TabStripModel::kNoTab, tabs_b->GetIndexOfWebContents(alpha));
    EXPECT_NE(TabStripModel::kNoTab, tabs_b->GetIndexOfWebContents(gamma));
    EXPECT_NE(TabStripModel::kNoTab, tabs_a->GetIndexOfWebContents(alpha));
  };
  expect_isolated();
  const int count_a = tabs_a->count();
  const int count_b = tabs_b->count();

  OpenBarWithCommand(window_a);
  CommandBarService* bar = GetBar(window_a);
  auto recorder = Record(bar);
  ASSERT_EQ(CommandBarErrorCode::kOk,
            bar->SetScope(bar->show_id(), CommandBarScope::kAllSpaces));
  expect_isolated();  // Listing B's tab moved nothing.

  std::optional<CommandBarSnapshot> snapshot =
      RunQuery(bar, *recorder, "gamma");
  ASSERT_TRUE(snapshot.has_value());
  const CommandBarItem* row =
      FindRow(*snapshot, CommandBarItemKind::kOtherSpaceTab, "GammaSecret");
  ASSERT_NE(row, nullptr);

  // The page cannot name a target: ids and handles other than the row's own
  // token resolve to nothing and change nothing.
  for (std::string_view forged : {"GammaSecret", "0", "1", "-1", ""}) {
    EXPECT_EQ(CommandBarErrorCode::kInvalidItem,
              bar->Execute(bar->show_id(), forged).error);
  }
  expect_isolated();

  ASSERT_EQ(CommandBarErrorCode::kOk,
            bar->Execute(bar->show_id(), row->id).error);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window_a) == nullptr; }));
  SpinFor(base::Milliseconds(300));
  expect_isolated();  // Selecting B's tab moved nothing either.
  EXPECT_EQ(count_a, tabs_a->count());
  EXPECT_EQ(count_b, tabs_b->count());
  EXPECT_EQ(gamma, tabs_b->GetActiveWebContents());

  recorder->Stop();
  CloseBrowserSynchronously(window_b);
  CloseBrowserSynchronously(window_a);
  GetSpaceService()->RemoveLocalSpace(space_b);
  GetSpaceService()->RemoveLocalSpace(space_a);
}

// Focus rules: only an explicit selection activates. A background change in
// another Space while the toggle is on (a tab appearing) never shows,
// activates or focuses that Space's window and does not disturb the open bar.
// The model has no change notification, so the new tab is not observed by the
// bar: it appears only because this test queries again, as the page does on the
// next keystroke. This is therefore a check that the re-query has no effect on
// focus, not a check of live updates (there are none).
IN_PROC_BROWSER_TEST_F(CommandBarBrowserTest,
                       AllSpacesBackgroundChangesNeverStealFocus) {
  const std::string space_a = CreateLocalSpace();
  ASSERT_FALSE(space_a.empty());
  const std::string space_b = CreateLocalSpace();
  ASSERT_FALSE(space_b.empty());
  BrowserWindowInterface* window_a = WindowOf(space_a);
  BrowserWindowInterface* window_b = WindowOf(space_b);
  ASSERT_NE(window_a, nullptr);
  ASSERT_NE(window_b, nullptr);
  AddBackgroundTab(window_b, "GammaSecret");
  Activate(window_a);
  window_b->GetWindow()->Hide();
  ASSERT_FALSE(window_b->GetWindow()->IsVisible());

  OpenBarWithCommand(window_a);
  CommandBarService* bar = GetBar(window_a);
  auto recorder = Record(bar);
  ASSERT_EQ(CommandBarErrorCode::kOk,
            bar->SetScope(bar->show_id(), CommandBarScope::kAllSpaces));
  const uint64_t show_id = bar->show_id();

  // A new tab appears in B in the background, then the bar is re-queried (the
  // page does this as the user types). The bar learns of the tab only from
  // this query.
  AddBackgroundTab(window_b, "DeltaLater");
  SpinFor(base::Milliseconds(300));
  std::optional<CommandBarSnapshot> snapshot =
      RunQuery(bar, *recorder, "delta");
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_NE(nullptr, FindRow(*snapshot, CommandBarItemKind::kOtherSpaceTab,
                             "DeltaLater"));

  // Nothing about B changed visibly; A kept focus and the bar is untouched.
  EXPECT_FALSE(window_b->GetWindow()->IsVisible());
  EXPECT_FALSE(window_b->GetWindow()->IsActive());
  // Focus stayed inside A's window group. While the bar is open its bubble is
  // the active widget (it takes activation so Esc and typing reach it), so A's
  // browser widget itself may report inactive; either way it is A's, never B's.
  ::views::Widget* bar_widget_a = FindBarWidget(window_a);
  EXPECT_TRUE(window_a->GetWindow()->IsActive() ||
              (bar_widget_a && bar_widget_a->IsActive()));
  EXPECT_TRUE(bar->IsShowing());
  EXPECT_EQ(show_id, bar->show_id());
  EXPECT_EQ(CommandBarScope::kAllSpaces, bar->scope());
  EXPECT_EQ(1, CountBarWidgets(window_a));

  recorder->Stop();
  bar->Hide();
  CloseBrowserSynchronously(window_b);
  CloseBrowserSynchronously(window_a);
  GetSpaceService()->RemoveLocalSpace(space_b);
  GetSpaceService()->RemoveLocalSpace(space_a);
}

// ---------------------------------------------------------------------------
// Labs preference only (QA-03). These cases run with NO --enable-features and
// NO --enable-cloud-browsing: the Labs toggle (the profile preference behind
// chrome://settings/labs) is the only user switch, and
// kCloudChromeCommandBar defaults to enabled so only a developer override can
// force the bar off (covered by CommandBarFlagOffBrowserTest above).
//
// A window's CommandBarService and its cloud row sources are created exactly
// once, when the window is built, from the profile's Spaces and Labs prefs at
// that moment. Toggling either therefore behaves like a relaunch for existing
// windows: new windows pick it up. The tests below set the pref on the Space
// profile and reopen the Space's window, which is what the user's flow does.

class CommandBarLabsBrowserTest : public InProcessBrowserTest {
 public:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    // No --enable-cloud-browsing and no feature override: only the real
    // preferences (Spaces on by default, Labs off by default) decide.
    command_line->AppendSwitch(switches::kSpacesFollowPrefForTesting);
  }

 protected:
  // Creates a persistent local Space and waits for its window. Returns the id,
  // or an empty string on timeout.
  std::string CreateLocalSpace() {
    SpaceBrowserService* service = GetSpaceService();
    const std::vector<std::string> before = service->registry()->GetSpaceIds();
    service->CreateLocalSpace();
    std::string created_id;
    const bool ready = base::test::RunUntil([&] {
      for (const std::string& id : service->registry()->GetSpaceIds()) {
        if (id.starts_with("local-") &&
            std::ranges::find(before, id) == before.end() &&
            service->registry()->GetBrowserWindow(id) &&
            service->registry()->GetProfile(id)) {
          created_id = id;
          return true;
        }
      }
      return false;
    });
    return ready ? created_id : std::string();
  }

  BrowserWindowInterface* WindowOf(const std::string& space_id) {
    return GetSpaceService()->registry()->GetBrowserWindow(space_id);
  }

  void Activate(BrowserWindowInterface* window) {
    window->GetWindow()->Show();
    window->GetWindow()->Activate();
    ASSERT_TRUE(
        base::test::RunUntil([&] { return window->GetWindow()->IsActive(); }));
  }

  // The Labs toggle itself: the profile preference behind
  // chrome://settings/labs. No switch, no feature flag.
  static void EnableLabs(Profile* profile) {
    ASSERT_NE(profile, nullptr);
    profile->GetPrefs()->SetBoolean(prefs::kCloudChromeBrowsingEnabled, true);
  }

  // Closes `window`, turns Labs on for its Space profile (kept alive by the
  // Space service across the close), and reopens the Space. Returns the new
  // window, which gets a CommandBarService because the pref is now on.
  BrowserWindowInterface* ReopenSpaceWithLabsOn(
      const std::string& space_id,
      BrowserWindowInterface* window) {
    return ReopenSpaceWithPref(space_id, window,
                               prefs::kCloudChromeBrowsingEnabled, true);
  }

  // Closes `window`, sets the boolean `pref` on its Space profile (kept alive
  // by the Space service across the close) and reopens the Space. Returns the
  // new window.
  BrowserWindowInterface* ReopenSpaceWithPref(const std::string& space_id,
                                              BrowserWindowInterface* window,
                                              const char* pref,
                                              bool value) {
    Profile* profile = window->GetProfile();
    CloseBrowserSynchronously(window);
    EXPECT_TRUE(
        base::test::RunUntil([&] { return WindowOf(space_id) == nullptr; }));
    profile->GetPrefs()->SetBoolean(pref, value);
    GetSpaceService()->ActivateSpace(space_id);
    BrowserWindowInterface* reopened = nullptr;
    EXPECT_TRUE(base::test::RunUntil([&] {
      reopened = WindowOf(space_id);
      return reopened != nullptr;
    }));
    return reopened;
  }

  // Starts a bar through IDC_NEW_TAB and waits for its bubble.
  void OpenBarWithCommand(BrowserWindowInterface* window) {
    ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));
    ASSERT_NE(GetBar(window), nullptr);
    ASSERT_TRUE(GetBar(window)->IsShowing());
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return FindBarWidget(window) != nullptr; }));
  }

  // Sends one query as the page would, with a fresh test query id, and returns
  // the snapshot it published synchronously.
  std::optional<CommandBarSnapshot> RunQuery(CommandBarService* service,
                                             SnapshotRecorder& recorder,
                                             std::string_view text) {
    const size_t before = recorder.snapshots().size();
    if (!service->Query(service->show_id(), next_query_id_++, text) ||
        recorder.snapshots().size() <= before) {
      return std::nullopt;
    }
    return recorder.snapshots()[before];
  }

  std::unique_ptr<SnapshotRecorder> Record(CommandBarService* service) {
    return std::make_unique<SnapshotRecorder>(service);
  }

  // Binds `window`'s local Space to a product Space at `generation`.
  bool Pair(BrowserWindowInterface* window,
            const std::string& product_space_id,
            uint64_t generation) {
    return GetSpaceService()->BindProductSpaceForWindow(
        window, product_space_id, "command-bar-test-channel", generation);
  }

  uint64_t next_query_id_ = kFirstTestQueryId;
};

// Spaces are on by default, so with no switch, no feature override and the
// preferences untouched a new Space window already has the bar: IDC_NEW_TAB
// (the command Cmd+T dispatches) opens it instead of a blank tab, and the "+"
// action opens the same bar. Labs (cloud browsing) is off, so the experimental
// cloud tab and Move rows are absent.
// The window the browser opens at startup, with no Space created by the test:
// this is what a user gets on a fresh install, and Cmd+T must open the bar
// there too, not a blank tab.
IN_PROC_BROWSER_TEST_F(CommandBarLabsBrowserTest, StartupWindowOpensBarOnCmdT) {
  BrowserWindowInterface* window = browser();
  Activate(window);
  ASSERT_NE(GetBar(window), nullptr);
  TabStripModel* tabs = window->GetTabStripModel();
  const int tabs_before = tabs->count();

  ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));
  EXPECT_EQ(tabs_before, tabs->count());
  EXPECT_TRUE(GetBar(window)->IsShowing());
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window) != nullptr; }));
}

IN_PROC_BROWSER_TEST_F(CommandBarLabsBrowserTest, SpacesOnByDefaultOpenBarOnCmdT) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);
  ASSERT_FALSE(window->GetProfile()->GetPrefs()->GetBoolean(
      prefs::kCloudChromeBrowsingEnabled));
  ASSERT_NE(GetBar(window), nullptr);
  TabStripModel* tabs = window->GetTabStripModel();
  const int tabs_before = tabs->count();

  // Cmd+T's command opens the bar, no blank tab.
  OpenBarWithCommand(window);
  CommandBarService* bar = GetBar(window);
  EXPECT_EQ(tabs_before, tabs->count());
  EXPECT_EQ(1, CountBarWidgets(window));

  // Labs off: no cloud tab status row and no Move row.
  auto recorder = Record(bar);
  std::optional<CommandBarSnapshot> snapshot = RunQuery(bar, *recorder, "");
  ASSERT_TRUE(snapshot.has_value());
  for (const CommandBarItem& item : snapshot->items) {
    SCOPED_TRACE(item.title);
    EXPECT_NE(CommandBarDisabledReason::kCloudTabsUnavailable,
              item.disabled_reason);
    EXPECT_NE(CommandBarItemKind::kSpaceMoveTab, item.kind);
  }
  recorder->Stop();

  bar->Hide();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window) == nullptr; }));

  // The "+" buttons invoke kActionNewTab; the same bar opens.
  InvokeNewTabAction(window);
  ASSERT_TRUE(GetBar(window)->IsShowing());
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window) != nullptr; }));
  EXPECT_EQ(tabs_before, tabs->count());

  GetBar(window)->Hide();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return FindBarWidget(window) == nullptr; }));
  CloseBrowserSynchronously(window);
  GetSpaceService()->RemoveLocalSpace(space_id);
}

// With Labs on, the experimental cloud features that cannot work yet are shown
// disabled with a reason, not pretending to work: the cloud rows report
// CLOUD_TABS_UNAVAILABLE, Sign in and Take over their stable codes, and
// executing any of them is refused. The Move row is left out.
IN_PROC_BROWSER_TEST_F(CommandBarLabsBrowserTest,
                       LabsOnShowsDisabledCloudRowsAndNoMoveRow) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(window, nullptr);
  Activate(window);

  BrowserWindowInterface* reopened = ReopenSpaceWithLabsOn(space_id, window);
  ASSERT_NE(reopened, nullptr);
  Activate(reopened);
  ASSERT_TRUE(Pair(reopened, "product-space-labs-only", /*generation=*/1));

  OpenBarWithCommand(reopened);
  CommandBarService* bar = GetBar(reopened);
  auto recorder = Record(bar);
  std::optional<CommandBarSnapshot> snapshot = RunQuery(bar, *recorder, "");
  ASSERT_TRUE(snapshot.has_value());

  // Cloud tabs: one disabled status row with a stable reason and a readable
  // explanation. No cloud data row is faked.
  const CommandBarItem* cloud = FindFirstRow(*snapshot, CommandBarItemKind::kStatus);
  ASSERT_NE(cloud, nullptr);
  EXPECT_FALSE(cloud->enabled);
  EXPECT_EQ(CommandBarDisabledReason::kCloudTabsUnavailable,
            cloud->disabled_reason);
  EXPECT_EQ("CLOUD_TABS_UNAVAILABLE",
            DisabledReasonCode(cloud->disabled_reason));
  EXPECT_FALSE(cloud->disabled_explanation.empty());

  // Move: the bar cannot move yet, so there is no row for it.
  EXPECT_EQ(nullptr, FindRow(*snapshot, CommandBarItemKind::kSpaceMoveTab,
                             "Move this tab to a Cloud Space"));

  // Sign in: disabled with its stable reason.
  const CommandBarItem* sign_in = FindFirstRow(*snapshot, CommandBarItemKind::kSignIn);
  ASSERT_NE(sign_in, nullptr);
  EXPECT_FALSE(sign_in->enabled);
  EXPECT_EQ(CommandBarDisabledReason::kSignInUnavailable,
            sign_in->disabled_reason);
  EXPECT_EQ("SIGN_IN_UNAVAILABLE", DisabledReasonCode(sign_in->disabled_reason));

  // Executing any of them is refused with the row's own reason.
  const uint64_t show_id = bar->show_id();
  for (const CommandBarItem* row :
       std::vector{cloud, sign_in}) {
    SCOPED_TRACE(row->title);
    const CommandBarService::ExecuteResult result =
        bar->Execute(show_id, row->id);
    EXPECT_EQ(CommandBarErrorCode::kRowDisabled, result.error);
    EXPECT_EQ(row->disabled_reason, result.disabled_reason);
  }
  EXPECT_TRUE(bar->IsShowing());

  recorder->Stop();
  bar->Hide();
  CloseBrowserSynchronously(reopened);
  GetSpaceService()->RemoveLocalSpace(space_id);
}

// Incognito keeps the stock new tab even with the Labs preference on.
IN_PROC_BROWSER_TEST_F(CommandBarLabsBrowserTest,
                       IncognitoKeepsStockNewTabWithLabsOn) {
  EnableLabs(browser()->GetProfile());
  BrowserWindowInterface* incognito = CreateIncognitoBrowser();
  ASSERT_NE(incognito, nullptr);
  ASSERT_TRUE(incognito->GetProfile()->IsOffTheRecord());
  // No bar exists for an off-the-record window, Labs on or not.
  EXPECT_EQ(nullptr, GetBar(incognito));
  TabStripModel* tabs = incognito->GetTabStripModel();
  const int tabs_before = tabs->count();

  ASSERT_TRUE(chrome::ExecuteCommand(incognito, IDC_NEW_TAB));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return tabs->count() == tabs_before + 1; }));
  EXPECT_EQ(0, CountBarWidgets(incognito));

  InvokeNewTabAction(incognito);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return tabs->count() == tabs_before + 2; }));
  EXPECT_EQ(0, CountBarWidgets(incognito));
}

// Spaces turned off in Settings (the Spaces preference false, no switch):
// stock new tab and no bar model at all in the next window, even though the
// command-bar feature defaults on.
IN_PROC_BROWSER_TEST_F(CommandBarLabsBrowserTest, SpacesOffKeepsStockNewTab) {
  Profile* profile = browser()->GetProfile();
  profile->GetPrefs()->SetBoolean(prefs::kCloudChromeSpacesEnabled, false);
  BrowserWindowInterface* window = CreateBrowser(profile);
  ASSERT_NE(window, nullptr);
  Activate(window);
  ASSERT_FALSE(window->GetProfile()->IsOffTheRecord());
  // The model does not exist, so nothing can open a bar.
  EXPECT_EQ(nullptr, GetBar(window));
  TabStripModel* tabs = window->GetTabStripModel();
  const int tabs_before = tabs->count();

  ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return tabs->count() == tabs_before + 1; }));
  EXPECT_EQ(0, CountBarWidgets(window));

  InvokeNewTabAction(window);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return tabs->count() == tabs_before + 2; }));
  EXPECT_EQ(0, CountBarWidgets(window));

  CloseBrowserSynchronously(window);
}

}  // namespace cloud_chrome::command_bar
