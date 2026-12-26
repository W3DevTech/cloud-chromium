// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/views/cloud_chrome/onboarding_window.h"

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/callback_list.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/process/kill.h"
#include "base/scoped_observation.h"
#include "base/task/single_thread_task_runner.h"
#include "build/build_config.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/first_run_landing.h"
#include "chrome/browser/cloud_chrome/onboarding/onboarding_host.h"
#include "chrome/browser/first_run/first_run.h"
#include "chrome/browser/lifetime/application_lifetime.h"
#include "chrome/browser/lifetime/application_lifetime_desktop.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/lifetime/termination_notification.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/accelerator_table.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/common/pref_names.h"
#include "components/keep_alive_registry/keep_alive_types.h"
#include "components/keep_alive_registry/scoped_keep_alive.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/context_menu_params.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/common/drop_data.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/views/background.h"
#include "ui/views/controls/webview/web_contents_delegate_views.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/layout/fill_layout.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"

#if BUILDFLAG(IS_LINUX)
#include "chrome/browser/shell_integration_linux.h"
#endif

#if BUILDFLAG(IS_MAC)
#include "chrome/browser/global_keyboard_shortcuts_mac.h"
#endif

namespace cloud_chrome::onboarding_window {

namespace {

constexpr char16_t kTitle[] = u"Welcome to Cloud Chromium";
// The mockup's layout.
constexpr int kWidth = 1280;
constexpr int kHeight = 800;
// Kept free around the window on a screen too small for that. Wayland does not
// say how much of the screen panels take, and the window has a title bar.
constexpr int kScreenMarginWidth = 48;
constexpr int kScreenMarginHeight = 96;
// The page's own background, so nothing flashes white while it loads.
constexpr SkColor kBackground = SkColorSetRGB(0xee, 0xf4, 0xff);

// Set once the window has been finished or closed: a first run shows it once.
bool g_dismissed = false;

// The window's content: the page and nothing else, at one size.
class ContentView : public views::View {
  METADATA_HEADER(ContentView, views::View)

 public:
  ContentView(const gfx::Size& size,
              base::RepeatingCallback<void(int)> run_command)
      : size_(size), run_command_(std::move(run_command)) {
    SetLayoutManager(std::make_unique<views::FillLayout>());
    SetBackground(views::CreateSolidBackground(kBackground));
    for (const AcceleratorMapping& entry : GetAcceleratorList()) {
      Add(ui::Accelerator(entry.keycode, entry.modifiers), entry.command_id);
    }
#if BUILDFLAG(IS_MAC)
    for (int command : {IDC_CLOSE_TAB, IDC_CLOSE_WINDOW, IDC_EXIT,
                        IDC_MINIMIZE_WINDOW}) {
      ui::Accelerator accelerator;
      if (GetDefaultMacAcceleratorForCommandId(command, &accelerator)) {
        Add(accelerator, command);
      }
    }
#endif
  }

  // views::View:
  gfx::Size CalculatePreferredSize(
      const views::SizeBounds& available_size) const override {
    return size_;
  }
  gfx::Size GetMinimumSize() const override { return size_; }
  gfx::Size GetMaximumSize() const override { return size_; }

  bool AcceleratorPressed(const ui::Accelerator& accelerator) override {
    run_command_.Run(commands_.at(accelerator));
    return true;
  }

 private:
  void Add(const ui::Accelerator& accelerator, int command) {
    if (command == IDC_CLOSE_TAB || command == IDC_CLOSE_WINDOW ||
        command == IDC_EXIT || command == IDC_MINIMIZE_WINDOW) {
      commands_[accelerator] = command;
      AddAccelerator(accelerator);
    }
  }

  const gfx::Size size_;
  const base::RepeatingCallback<void(int)> run_command_;
  std::map<ui::Accelerator, int> commands_;
};

BEGIN_METADATA(ContentView)
END_METADATA

class Window : public onboarding::OnboardingHost,
               public ::views::WebContentsDelegateViews<Window>,
               public content::WebContentsObserver,
               public ProfileObserver {
 public:
  // The one window. Deleted through Destroy().
  static Window* current() { return static_cast<Window*>(Get()); }

  Window(Profile* profile,
         bool first_run,
         bool session_deferred,
         BrowserWindowInterface* opener)
      : first_run_(first_run),
        session_deferred_(session_deferred),
        keep_alive_(std::make_unique<ScopedKeepAlive>(
            KeepAliveOrigin::USER_MANAGER_VIEW,
            KeepAliveRestartOption::DISABLED)),
        profile_(profile) {
    Set(this);
    if (opener) {
      opener_ = opener->GetWeakPtr();
    }
    Hold(profile);
    profile_observation_.Observe(profile);
    closing_subscription_ = chrome::AddClosingAllBrowsersCallback(
        base::BindRepeating(&Window::OnClosingAllBrowsers,
                            base::Unretained(this)));
    terminating_subscription_ =
        browser_shutdown::AddAppTerminatingCallback(base::BindOnce(
            &Window::Destroy, base::Unretained(this), /*quitting=*/true));

    contents_ = content::WebContents::Create(
        content::WebContents::CreateParams(profile));
    contents_->SetDelegate(this);
    contents_->SetPageBaseBackgroundColor(kBackground);
    Observe(contents_.get());

    gfx::Size size(kWidth, kHeight);
    if (display::Screen* screen = display::Screen::Get()) {
      gfx::Size room = screen->GetPrimaryDisplay().work_area_size();
      room.Enlarge(-kScreenMarginWidth, -kScreenMarginHeight);
      if (!room.IsEmpty()) {
        size.SetToMin(room);
      }
    }
    auto content = std::make_unique<ContentView>(
        size, base::BindRepeating(&Window::RunCommand,
                                  base::Unretained(this)));
    auto web_view = std::make_unique<views::WebView>();
    web_view->SetWebContents(contents_.get());
    web_view_ = content->AddChildView(std::move(web_view));
    // Window shortcuts work while the page has the keyboard; Tab stays the
    // page's.
    SetReferenceView(web_view_);
    SetAcceleratorHandling(
        ::views::WebContentsAcceleratorHandling::kProcessBeforeRenderer);

    delegate_ = std::make_unique<views::WidgetDelegate>();
    delegate_->SetTitle(std::u16string(kTitle));
    delegate_->SetCanResize(false);
    delegate_->SetCanMaximize(false);
    delegate_->SetCanFullscreen(false);
    delegate_->SetCanMinimize(true);
    delegate_->SetContentsView(std::move(content));
    delegate_->SetInitiallyFocusedView(web_view_);

    views::Widget::InitParams params(
        views::Widget::InitParams::CLIENT_OWNS_WIDGET);
    params.delegate = delegate_.get();
#if BUILDFLAG(IS_LINUX)
    params.wm_class_name = shell_integration_linux::GetProgramClassName();
    params.wm_class_class = shell_integration_linux::GetProgramClassClass();
    params.wayland_app_id = params.wm_class_class;
#endif
    widget_ = std::make_unique<views::Widget>();
    widget_->Init(std::move(params));
    widget_->MakeCloseSynchronous(
        base::BindOnce(&Window::OnCloseRequested, base::Unretained(this)));

    contents_->GetController().LoadURL(
        first_run ? GetOnboardingResumeUrl() : GURL(kOnboardingUrl),
        content::Referrer(), ui::PAGE_TRANSITION_AUTO_TOPLEVEL, std::string());
    widget_->Show();
    widget_->Activate();
    contents_->Focus();
  }

  ~Window() override = default;

  void AddLaunch(Profile* profile, LaunchCallback launch) {
    Hold(profile);
    launches_.push_back(std::move(launch));
  }

  views::Widget* widget() { return widget_.get(); }

  // onboarding::OnboardingHost:
  content::WebContents* contents() override { return contents_.get(); }
  BrowserWindowInterface* opener_window() override { return opener_.get(); }
  bool first_run() const override { return first_run_; }
  bool session_deferred() const override { return session_deferred_; }
  void Activate() override {
    widget_->Show();
    widget_->Activate();
    contents_->Focus();
  }
  void Finish() override {
    // Posted: this is asked for by the page that goes away with the window.
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&Window::Destroy, weak_factory_.GetWeakPtr(),
                       /*quitting=*/false));
  }

  // content::WebContentsDelegate:
  // Anything that needs a tab gets a small browser window of its own: there is
  // no tab strip here (the account sign-in, for one).
  content::WebContents* OpenURLFromTab(
      content::WebContents* source,
      const content::OpenURLParams& params,
      base::OnceCallback<void(content::NavigationHandle&)>
          navigation_handle_callback) override {
    OpenInBrowser(params.url);
    return nullptr;
  }
  content::WebContents* AddNewContents(
      content::WebContents* source,
      std::unique_ptr<content::WebContents> new_contents,
      const GURL& target_url,
      WindowOpenDisposition disposition,
      const blink::mojom::WindowFeatures& window_features,
      bool user_gesture,
      bool* was_blocked) override {
    OpenInBrowser(target_url);
    return nullptr;
  }
  bool HandleContextMenu(content::RenderFrameHost& render_frame_host,
                         const content::ContextMenuParams& params) override {
    return true;
  }
  bool CanDragEnter(content::WebContents* source,
                    const content::DropData& data,
                    blink::DragOperationsMask operations_allowed) override {
    return false;
  }

  // content::WebContentsObserver:
  void DidFinishNavigation(content::NavigationHandle* navigation) override {
    if (first_run_ && navigation->IsInPrimaryMainFrame() &&
        navigation->HasCommitted() && navigation->IsSameDocument()) {
      SaveOnboardingStep(navigation->GetURL().ref());
    }
  }

  // There is no reload button here: a page that crashed comes back at its step,
  // once.
  void PrimaryMainFrameRenderProcessGone(
      base::TerminationStatus status) override {
    if (!reloaded_after_crash_ && !browser_shutdown::HasShutdownStarted()) {
      reloaded_after_crash_ = true;
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(&Window::Reload,
                                    weak_factory_.GetWeakPtr()));
    }
  }

  // ProfileObserver:
  void OnProfileWillBeDestroyed(Profile* profile) override {
    Destroy(/*quitting=*/true);
  }

 private:
  void Hold(Profile* profile) {
    if (auto hold = ScopedProfileKeepAlive::TryAcquire(
            profile, ProfileKeepAliveOrigin::kCloudChromeSpace)) {
      profile_holds_.push_back(std::move(hold));
    }
  }

  void Reload() {
    contents_->GetController().Reload(content::ReloadType::NORMAL,
                                      /*check_for_repost=*/false);
  }

  void OpenInBrowser(const GURL& url) {
    if (!url.is_valid()) {
      return;
    }
    NavigateParams params(profile_, url, ui::PAGE_TRANSITION_LINK);
    params.disposition = WindowOpenDisposition::kNewPopup;
    params.window_action = NavigateParams::WindowAction::kShowWindow;
    params.window_features.bounds = gfx::Rect(0, 0, 600, 720);
    Navigate(&params);
  }

  void RunCommand(int command) {
    switch (command) {
      case IDC_EXIT:
        chrome::AttemptUserExit();
        break;
      case IDC_MINIMIZE_WINDOW:
        widget_->Minimize();
        break;
      default:
        widget_->Close();
    }
  }

  // The close button, the close shortcut or the window manager.
  void OnCloseRequested(views::Widget::ClosedReason reason) {
    widget_->Hide();
    Finish();
  }

  void OnClosingAllBrowsers(bool closing) {
    if (closing) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&Window::Destroy, weak_factory_.GetWeakPtr(),
                         /*quitting=*/true));
    }
  }

  // Deletes the window. Unless the app is quitting, the browser opens first;
  // on quit an unfinished onboarding stays pending for the next start.
  void Destroy(bool quitting) {
    Set(nullptr);
    weak_factory_.InvalidateWeakPtrs();
    closing_subscription_ = {};
    terminating_subscription_ = {};
    profile_observation_.Reset();
    std::vector<LaunchCallback> launches = std::move(launches_);
    if (!quitting) {
      if (first_run_) {
        g_dismissed = true;
        ClearOnboardingPending();
      }
      for (LaunchCallback& launch : launches) {
        std::move(launch).Run(true);
      }
    }
    Observe(nullptr);
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
    widget_.reset();
    delegate_.reset();
    contents_->SetDelegate(nullptr);
    contents_.reset();
    profile_ = nullptr;
    delete this;
  }

  const bool first_run_;
  const bool session_deferred_;
  bool reloaded_after_crash_ = false;
  // Released last, after the browser has its windows.
  std::unique_ptr<ScopedKeepAlive> keep_alive_;
  std::vector<std::unique_ptr<ScopedProfileKeepAlive>> profile_holds_;
  raw_ptr<Profile> profile_;
  base::WeakPtr<BrowserWindowInterface> opener_;
  std::vector<LaunchCallback> launches_;
  std::unique_ptr<content::WebContents> contents_;
  std::unique_ptr<views::WidgetDelegate> delegate_;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<views::WebView> web_view_ = nullptr;
  base::CallbackListSubscription closing_subscription_;
  base::CallbackListSubscription terminating_subscription_;
  base::ScopedObservation<Profile, ProfileObserver> profile_observation_{this};
  base::WeakPtrFactory<Window> weak_factory_{this};
};

// The sidebar's older hint about Spaces does not come up next to the
// onboarding, which explains them.
void DismissSpacesHint(Profile* profile) {
  profile->GetPrefs()->SetBoolean(
      prefs::kCloudChromeStatusHintDismissed, true);
}

}  // namespace

bool MaybeHoldBrowserLaunch(const base::CommandLine& command_line,
                            Profile* profile,
                            bool is_process_startup,
                            LaunchCallback launch) {
  if (!profile->IsRegularProfile()) {
    return false;
  }
  if (Window* window = Window::current()) {
    // The guide opened from Settings is next to a running browser.
    if (!window->first_run()) {
      return false;
    }
    if (is_process_startup || !command_line.GetArgs().empty()) {
      window->AddLaunch(profile, std::move(launch));
    }
    window->Activate();
    return true;
  }
  const bool is_first_run = first_run::IsChromeFirstRun();
  if (g_dismissed || command_line.HasSwitch("headless") ||
      !ShouldShowFirstRunWindow(is_first_run)) {
    return false;
  }
  MarkOnboardingPending();
  DismissSpacesHint(profile);
  Window* window = new Window(profile, /*first_run=*/true,
                              /*session_deferred=*/!is_first_run, nullptr);
  window->AddLaunch(profile, std::move(launch));
  return true;
}

void Show(Profile* profile) {
  if (!profile || !profile->IsRegularProfile()) {
    return;
  }
  if (Window* window = Window::current()) {
    window->Activate();
    return;
  }
  BrowserWindowInterface* opener =
      GlobalBrowserCollection::GetInstance()->GetActiveBrowser();
  if (opener && (opener->GetProfile() != profile ||
                 opener->GetType() != BrowserWindowInterface::TYPE_NORMAL)) {
    opener = nullptr;
  }
  DismissSpacesHint(profile);
  new Window(profile, /*first_run=*/false, /*session_deferred=*/false, opener);
}

bool IsOpen() {
  return Window::current() != nullptr;
}

views::Widget* GetWidgetForTesting() {
  Window* window = Window::current();
  return window ? window->widget() : nullptr;
}

}  // namespace cloud_chrome::onboarding_window
