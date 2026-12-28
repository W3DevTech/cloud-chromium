// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_window_switcher.h"

#include <algorithm>
#include <utility>

#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "base/auto_reset.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sessions/session_restore.h"
#include "chrome/browser/tab_list/constants.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/thumbnails/background_thumbnail_video_capturer.h"
#include "chrome/browser/ui/thumbnails/thumbnail_capture_info.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "net/http/http_response_headers.h"
#include "net/http/http_status_code.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/base/base_window.h"
#include "ui/base/mojom/window_show_state.mojom.h"
#include "ui/gfx/geometry/size_conversions.h"
#include "url/gurl.h"

namespace cloud_chrome::spaces {

namespace {

constexpr char16_t kDefaultSpaceName[] = u"Space";
constexpr base::TimeDelta kSettleCheckDelay = base::Milliseconds(300);
// Startup is over this long after its last window or finished restore.
constexpr base::TimeDelta kStartupRestoreSettle = base::Seconds(1);
constexpr base::TimeDelta kKeepLiveRefresh = base::Seconds(2);
// Background thumbnail refresh target size (spaces layout spec §3).
constexpr int kMaxThumbnailWidthPx = 960;
// Abandons a background capture whose renderer never hands over a frame.
constexpr base::TimeDelta kThumbnailCaptureWatchdog = base::Seconds(5);

bool IsOnScreen(BrowserWindowInterface* window) {
  return window && window->GetWindow() && window->GetWindow()->IsVisible() &&
         !window->GetWindow()->IsMinimized();
}

}  // namespace

// Watches the destination tab of a cross-profile transfer (TransferTabToSpace).
// The source tab closes only once the destination successfully committed the
// transferred URL; a destination that navigates elsewhere, commits an error
// page (a network error or a 4xx/5xx response), is destroyed, or a source tab
// that changed since the drop leaves the source tab open (the transfer limits:
// URL reopen only, no page state or login migration).
class SpaceWindowSwitcher::SpaceTabTransfer
    : public content::WebContentsObserver {
 public:
  SpaceTabTransfer(base::WeakPtr<SpaceWindowSwitcher> switcher,
                   base::WeakPtr<BrowserWindowInterface> source,
                   tabs::TabHandle source_tab,
                   GURL url)
      : switcher_(std::move(switcher)),
        source_(std::move(source)),
        source_tab_(source_tab),
        url_(std::move(url)) {}

  SpaceTabTransfer(const SpaceTabTransfer&) = delete;
  SpaceTabTransfer& operator=(const SpaceTabTransfer&) = delete;
  ~SpaceTabTransfer() override = default;

  void Watch(content::WebContents* target_contents) {
    Observe(target_contents);
  }

 private:
  // content::WebContentsObserver:
  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (!handle->IsInPrimaryMainFrame() || !handle->HasCommitted()) {
      return;
    }
    content::WebContents* target = web_contents();
    // Only the transferred URL confirms the transfer; a destination that
    // navigated elsewhere is not a confirmation and keeps the source open.
    bool confirmed = target && target->GetLastCommittedURL() == url_;
    if (confirmed) {
      // A committed error page keeps the requested URL as its last committed
      // URL (and a 4xx/5xx page commits normally with it), but neither is a
      // working page: only a successful 2xx commit of the transferred URL
      // counts as the target confirming the page.
      const net::HttpResponseHeaders* headers = handle->GetResponseHeaders();
      confirmed = !handle->IsErrorPage() && !handle->IsDownload() &&
                  (!headers || (headers->response_code() >= net::HTTP_OK &&
                                headers->response_code() <
                                    net::HTTP_MULTIPLE_CHOICES));
    }
    Settle(confirmed);
  }

  void WebContentsDestroyed() override { Settle(/*confirmed=*/false); }

  void Settle(bool confirmed) {
    if (settled_) {
      return;
    }
    settled_ = true;
    Observe(nullptr);
    if (confirmed) {
      CloseSourceIfUnchanged();
    }
    // Settle is called from this object's own observer callback; erase it from
    // the switcher's list on a later task so it is never destroyed in place.
    // `this` stays alive while the switcher does: the switcher's
    // `tab_transfers_` vector owns it, and a dead switcher receiver makes the
    // callback a no-op.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&SpaceWindowSwitcher::OnSpaceTabTransferSettled,
                       switcher_, base::Unretained(this)));
  }

  void CloseSourceIfUnchanged() {
    BrowserWindowInterface* source = source_.get();
    if (!source || source->IsDeleteScheduled()) {
      return;
    }
    TabListInterface* tabs = TabListInterface::From(source);
    if (!tabs) {
      return;
    }
    const int index = tabs->GetIndexOfTab(source_tab_);
    if (index == tab_list::kNoTabIndex) {
      return;
    }
    tabs::TabInterface* tab = tabs->GetTab(index);
    content::WebContents* contents = tab ? tab->GetContents() : nullptr;
    if (!contents || contents->GetLastCommittedURL() != url_) {
      // The tab moved on since the drop; leave it open.
      return;
    }
    tabs->CloseTab(source_tab_);
  }

  base::WeakPtr<SpaceWindowSwitcher> switcher_;
  base::WeakPtr<BrowserWindowInterface> source_;
  tabs::TabHandle source_tab_;
  GURL url_;
  bool settled_ = false;
};

SpaceWindowSwitcher::SpaceWindowSwitcher()
    : eligibility_(base::BindRepeating(&SpaceWindowSwitcher::IsEligibleWindow)) {
  browser_collection_observation_.Observe(
      GlobalBrowserCollection::GetInstance());
  // Session restore shows and activates the restored windows one after the
  // other, so the Space to keep is only known once it has finished.
  session_restored_subscription_ =
      SessionRestore::RegisterOnSessionRestoredCallback(base::BindRepeating(
          [](base::WeakPtr<SpaceWindowSwitcher> self, Profile*, int) {
            if (self) {
              self->startup_restored_ = true;
              self->ExtendStartupRestore();
              // Settle right away, in the task that finished the restore:
              // focus events for the restored windows can still arrive
              // afterwards and must find the other Spaces already hidden.
              self->EnforceSingleVisibleSpace(/*restore_finished=*/true);
              self->ScheduleSettleCheck();
            }
          },
          weak_ptr_factory_.GetWeakPtr()));
  GlobalBrowserCollection::GetInstance()->ForEach(
      [this](BrowserWindowInterface* window) {
        if (IsEligible(window)) {
          Track(window);
        }
        return true;
      });
}

SpaceWindowSwitcher::~SpaceWindowSwitcher() = default;

// static
bool SpaceWindowSwitcher::IsEligibleWindow(BrowserWindowInterface* window) {
  return window && window->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
         IsSpaceLayoutEnabled(window->GetProfile());
}

void SpaceWindowSwitcher::SetEligibilityForTesting(
    EligibilityCallback eligibility) {
  eligibility_ = std::move(eligibility);
}

bool SpaceWindowSwitcher::IsEligible(BrowserWindowInterface* window) const {
  return window && !window->IsDeleteScheduled() && eligibility_.Run(window);
}

std::vector<BrowserWindowInterface*> SpaceWindowSwitcher::GetSpaces() const {
  std::vector<BrowserWindowInterface*> spaces;
  for (BrowserWindowInterface* window : order_) {
    spaces.push_back(window);
  }
  return spaces;
}

bool SpaceWindowSwitcher::IsSpace(BrowserWindowInterface* window) const {
  return state_.contains(window);
}

void SpaceWindowSwitcher::ReorderSpace(BrowserWindowInterface* window,
                                       size_t new_index) {
  auto it = std::find(order_.begin(), order_.end(), window);
  if (it == order_.end() || order_.empty()) {
    return;
  }
  if (new_index >= order_.size()) {
    new_index = order_.size() - 1;
  }
  const size_t old_index =
      static_cast<size_t>(std::distance(order_.begin(), it));
  if (old_index == new_index) {
    return;
  }
  raw_ptr<BrowserWindowInterface> moved = *it;
  order_.erase(it);
  order_.insert(order_.begin() + static_cast<ptrdiff_t>(new_index), moved);
  NotifyChanged();
}

BrowserWindowInterface* SpaceWindowSwitcher::GetSpaceForWebContents(
    content::WebContents* contents) const {
  if (!contents) {
    return nullptr;
  }
  for (BrowserWindowInterface* window : GetSpaces()) {
    TabListInterface* tabs = TabListInterface::From(window);
    if (!tabs) {
      continue;
    }
    for (tabs::TabInterface* tab : tabs->GetAllTabs()) {
      if (tab && tab->GetContents() == contents) {
        return window;
      }
    }
  }
  return nullptr;
}

void SpaceWindowSwitcher::TransferTabToSpace(
    BrowserWindowInterface* source,
    BrowserWindowInterface* target,
    content::WebContents* contents) {
  if (!contents || !source || !target || source == target ||
      !IsSpace(source) || !IsSpace(target) || source->IsDeleteScheduled() ||
      target->IsDeleteScheduled()) {
    return;
  }
  // Same-profile moves are a plain tab move handled by the drag target that
  // owns the dropped tab; only a different profile needs the URL transfer.
  if (source->GetProfile() == target->GetProfile()) {
    return;
  }
  TabListInterface* source_tabs = TabListInterface::From(source);
  TabListInterface* target_tabs = TabListInterface::From(target);
  if (!source_tabs || !target_tabs) {
    return;
  }
  tabs::TabInterface* source_tab = nullptr;
  for (tabs::TabInterface* tab : source_tabs->GetAllTabs()) {
    if (tab && tab->GetContents() == contents) {
      source_tab = tab;
      break;
    }
  }
  if (!source_tab) {
    return;
  }
  const GURL url = contents->GetLastCommittedURL();
  // The URL-only limits shared with the command bar's Move and the sidebar's
  // cross-Space drop: http(s) pages without embedded credentials only.
  if (!url.SchemeIsHTTPOrHTTPS() || url.has_username() ||
      url.has_password()) {
    return;
  }
  // A WebContents cannot move between profiles. The transfer reopens only the
  // URL in the target Space and closes the source tab once the target confirms
  // the page; until then the source stays open.
  tabs::TabInterface* opened =
      target_tabs->OpenTab(url, /*index=*/-1, /*foreground=*/true);
  content::WebContents* opened_contents =
      opened ? opened->GetContents() : nullptr;
  if (!opened_contents) {
    return;
  }
  auto transfer =
      std::make_unique<SpaceTabTransfer>(weak_ptr_factory_.GetWeakPtr(),
                                         source->GetWeakPtr(),
                                         source_tab->GetHandle(), url);
  transfer->Watch(opened_contents);
  tab_transfers_.push_back(std::move(transfer));
}

std::vector<BrowserWindowInterface*> SpaceWindowSwitcher::GetSpacesByRecency()
    const {
  std::vector<BrowserWindowInterface*> spaces = GetSpaces();
  std::stable_sort(spaces.begin(), spaces.end(),
                   [this](BrowserWindowInterface* a, BrowserWindowInterface* b) {
                     return state_.at(a).last_used > state_.at(b).last_used;
                   });
  return spaces;
}

void SpaceWindowSwitcher::Track(BrowserWindowInterface* window) {
  if (state_.contains(window)) {
    return;
  }
  order_.push_back(window);
  state_[window];
  ExtendStartupRestore();
  if (!visible_space_ && IsOnScreen(window)) {
    visible_space_ = window;
    MarkUsed(window);
  }
  NotifyChanged();
}

void SpaceWindowSwitcher::MarkUsed(BrowserWindowInterface* window) {
  auto it = state_.find(window);
  if (it != state_.end()) {
    it->second.last_used = ++use_counter_;
  }
  if (window == visible_space_) {
    SaveLastSpace();
  }
}

void SpaceWindowSwitcher::SetLastSpaceStore(IsLastSpaceCallback is_last,
                                            LastSpaceSaver saver) {
  is_last_space_ = std::move(is_last);
  last_space_saver_ = std::move(saver);
  ExtendStartupRestore();
}

void SpaceWindowSwitcher::ExtendStartupRestore() {
  if (is_last_space_) {
    startup_restore_timer_.Start(FROM_HERE, kStartupRestoreSettle, this,
                                 &SpaceWindowSwitcher::EndStartupRestore);
  }
}

void SpaceWindowSwitcher::SaveLastSpace() {
  if (!visible_space_ || !last_space_saver_ || is_last_space_ ||
      browser_shutdown::IsTryingToQuit() ||
      browser_shutdown::HasShutdownStarted()) {
    return;
  }
  last_space_saver_.Run(visible_space_);
}

void SpaceWindowSwitcher::EndStartupRestore() {
  startup_restore_timer_.Stop();
  if (is_last_space_) {
    is_last_space_.Reset();
    SaveLastSpace();
  }
}

void SpaceWindowSwitcher::SwitchTo(BrowserWindowInterface* target) {
  if (!IsSpace(target) || target->IsDeleteScheduled()) {
    return;
  }
  EndStartupRestore();
  if (target == visible_space_ && IsOnScreen(target)) {
    target->GetWindow()->Activate();
    return;
  }
  Adopt(target, /*match_frame=*/true);
}

void SpaceWindowSwitcher::Adopt(BrowserWindowInterface* target,
                                bool match_frame) {
  base::AutoReset<bool> switching(&switching_, true);
  BrowserWindowInterface* previous =
      visible_space_ && visible_space_ != target && IsOnScreen(visible_space_)
          ? visible_space_.get()
          : nullptr;

  ui::BaseWindow* target_window = target->GetWindow();
  if (previous && match_frame) {
    if (will_hide_callback_) {
      will_hide_callback_.Run(previous);
    }
    // The swap-away capture just refreshed the previous Space's thumbnail, so
    // the background refresh must not capture it again within one interval.
    auto previous_state = state_.find(previous);
    if (previous_state != state_.end()) {
      previous_state->second.last_thumbnail_refresh = base::TimeTicks::Now();
    }
    ui::BaseWindow* previous_window = previous->GetWindow();
    if (previous_window->IsMaximized()) {
      target_window->SetBounds(previous_window->GetRestoredBounds());
      target_window->Maximize();
    } else {
      if (target_window->IsMaximized()) {
        target_window->Restore();
      }
      target_window->SetBounds(previous_window->GetBounds());
    }
  }

  if (!IsOnScreen(target)) {
    target_window->Show();
  }
  if (!target->IsActive()) {
    target_window->Activate();
  }

  visible_space_ = target;
  MarkUsed(target);
  state_[target].hidden_by_adopt = false;

  // Hide every other on-screen Space window so only one is presented.
  for (BrowserWindowInterface* window : GetSpaces()) {
    // A minimized window still counts as shown until it is hidden, so it is
    // hidden as well (session restore brings back a minimized Space window).
    if (window != target && window->GetWindow() &&
        window->GetWindow()->IsVisible()) {
      window->GetWindow()->Hide();
      state_[window].hidden_by_adopt = true;
    }
  }
  UpdateKeepLive();
  NotifyChanged();
  ScheduleSettleCheck();
}

void SpaceWindowSwitcher::ScheduleSettleCheck() {
  if (settle_check_pending_) {
    return;
  }
  settle_check_pending_ = true;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<SpaceWindowSwitcher> self) {
            if (self) {
              self->settle_check_pending_ = false;
              self->EnforceSingleVisibleSpace();
            }
          },
          weak_ptr_factory_.GetWeakPtr()),
      kSettleCheckDelay);
}

bool SpaceWindowSwitcher::IsRestoringSessions() const {
  for (BrowserWindowInterface* window : order_) {
    if (window->GetProfile() &&
        SessionRestore::IsRestoring(window->GetProfile())) {
      return true;
    }
  }
  return false;
}

void SpaceWindowSwitcher::EnforceSingleVisibleSpace(bool restore_finished) {
  if (browser_shutdown::IsTryingToQuit() ||
      browser_shutdown::HasShutdownStarted() ||
      (adoption_veto_ && adoption_veto_.Run())) {
    return;
  }
  if (!restore_finished && IsRestoringSessions()) {
    // Checked again once the restore has finished.
    ScheduleSettleCheck();
    return;
  }
  BrowserWindowInterface* keep = visible_space_;
  // Startup restores one profile after the other, and each brings its own
  // window to the front. Show the Space the person left, whichever came last.
  bool is_last_space = false;
  if (is_last_space_ && startup_restored_) {
    for (BrowserWindowInterface* window : GetSpaces()) {
      if (!window->IsDeleteScheduled() && is_last_space_.Run(window)) {
        keep = window;
        is_last_space = true;
        break;
      }
    }
  }
  if (!is_last_space && (!keep || !IsOnScreen(keep))) {
    keep = nullptr;
    for (BrowserWindowInterface* window : GetSpacesByRecency()) {
      if (IsOnScreen(window)) {
        keep = window;
        break;
      }
    }
  }
  if (!keep) {
    return;
  }
  bool others_visible = false;
  for (BrowserWindowInterface* window : GetSpaces()) {
    others_visible |= window != keep && window->GetWindow() &&
                      window->GetWindow()->IsVisible();
  }
  if (others_visible || keep != visible_space_) {
    Adopt(keep, /*match_frame=*/false);
  }
}

bool SpaceWindowSwitcher::WasOpenedHidden(
    BrowserWindowInterface* window) const {
  auto it = state_.find(window);
  return it != state_.end() && it->second.opened_hidden;
}

void SpaceWindowSwitcher::SetAutoRevealCallback(AutoRevealCallback callback) {
  auto_reveal_ = std::move(callback);
}

void SpaceWindowSwitcher::CreateSpace(Profile* profile,
                                      CreateCallback callback,
                                      CreateOptions options) {
  if (!profile || !IsSpaceLayoutEnabled(profile)) {
    if (callback) {
      std::move(callback).Run(nullptr);
    }
    return;
  }
  const bool show = options.show && !options.for_agent;
  BrowserWindowCreateParams create_params(
      *profile, /*from_user_gesture=*/!options.for_agent);
  create_params.should_trigger_session_restore = false;
  if (options.for_agent) {
    // Restoring it would replace the session the person left in this profile
    // and bring back a window they may never have seen.
    create_params.omit_from_session_restore = true;
    create_params.initial_bounds = options.bounds;
    create_params.initial_show_state = ui::mojom::WindowShowState::kNormal;
  }
  CreateBrowserWindow(
      std::move(create_params),
      base::BindOnce(
          [](base::WeakPtr<SpaceWindowSwitcher> switcher,
             CreateCallback callback, bool show, bool for_agent,
             BrowserWindowInterface* window) {
            if (switcher && window) {
              if (for_agent) {
                // Before the first tab, which others look at.
                switcher->Track(window);
                SpaceState& state = switcher->state_[window];
                state.opened_hidden = true;
                // An activation reported for it is stale, as for a window
                // that Adopt() hid.
                state.hidden_by_adopt = true;
              }
              if (TabListInterface* tab_list =
                      TabListInterface::From(window);
                  tab_list && tab_list->GetTabCount() == 0) {
                tab_list->OpenTab(GURL(), /*index=*/-1, /*foreground=*/true);
              }
              switcher->Track(window);
              if (show) {
                switcher->SwitchTo(window);
              }
              // Usage statistics, if the person agreed.
              analytics::Record(analytics::Event::kSpaceCreated);
            }
            if (callback) {
              std::move(callback).Run(switcher ? window : nullptr);
            }
          },
          weak_ptr_factory_.GetWeakPtr(), std::move(callback), show,
          options.for_agent));
}

void SpaceWindowSwitcher::CloseSpace(BrowserWindowInterface* window) {
  if (IsSpace(window) && window->GetWindow()) {
    window->GetWindow()->Close();
  }
}

bool SpaceWindowSwitcher::RequestCloseSpace(BrowserWindowInterface* window) {
  if (!IsSpace(window) || window->IsDeleteScheduled() || !window->GetWindow()) {
    return false;
  }
  TabListInterface* tabs = TabListInterface::From(window);
  const int tab_count = tabs ? tabs->GetTabCount() : 1;
  if (tab_count <= 1) {
    // One tab: the Space closes without asking (spaces layout spec §5).
    CloseSpace(window);
    return true;
  }
  if (closing_confirmations_.contains(window)) {
    return true;
  }
  ++close_confirmation_count_;
  if (close_confirmation_response_for_testing_.has_value()) {
    if (*close_confirmation_response_for_testing_) {
      CloseSpace(window);
    }
    return true;
  }
  if (!close_confirmation_callback_) {
    // No dialog layer is available; honour the close request as asked.
    CloseSpace(window);
    return true;
  }
  closing_confirmations_.insert(window);
  close_confirmation_callback_.Run(
      window,
      base::BindOnce(
          [](base::WeakPtr<SpaceWindowSwitcher> switcher,
             base::WeakPtr<BrowserWindowInterface> window, bool accepted) {
            if (!switcher) {
              return;
            }
            // The window may have gone away while the dialog was open; a
            // WeakPtr avoids acting on a freed pointer whose address the
            // allocator could reuse. Erase only compares the address.
            switcher->closing_confirmations_.erase(window.get());
            if (accepted && window && switcher->IsSpace(window.get())) {
              switcher->CloseSpace(window.get());
            }
          },
          weak_ptr_factory_.GetWeakPtr(), window->GetWeakPtr()));
  return true;
}

void SpaceWindowSwitcher::SetCloseConfirmationCallback(
    CloseConfirmationCallback callback) {
  close_confirmation_callback_ = std::move(callback);
}

void SpaceWindowSwitcher::SetCloseConfirmationResponseForTesting(
    std::optional<bool> accepted) {
  close_confirmation_response_for_testing_ = accepted;
}

std::u16string SpaceWindowSwitcher::GetName(
    BrowserWindowInterface* window) const {
  auto it = state_.find(window);
  if (it == state_.end()) {
    return kDefaultSpaceName;
  }
  if (!it->second.name.empty()) {
    return it->second.name;
  }
  // Read when asked for, so it does not matter whether the switcher or the
  // registry saw a restored window first.
  std::u16string saved =
      name_loader_ ? name_loader_.Run(window) : std::u16string();
  return saved.empty() ? kDefaultSpaceName : saved;
}

bool SpaceWindowSwitcher::HasName(BrowserWindowInterface* window) const {
  auto it = state_.find(window);
  return it != state_.end() &&
         (!it->second.name.empty() ||
          (name_loader_ && !name_loader_.Run(window).empty()));
}

void SpaceWindowSwitcher::SetName(BrowserWindowInterface* window,
                                  std::u16string name) {
  auto it = state_.find(window);
  if (it == state_.end()) {
    return;
  }
  it->second.name = std::move(name);
  if (name_saver_) {
    name_saver_.Run(window, it->second.name);
  }
  NotifyChanged();
}

void SpaceWindowSwitcher::SetNameStore(NameLoader loader, NameSaver saver) {
  name_loader_ = std::move(loader);
  name_saver_ = std::move(saver);
}

gfx::ImageSkia SpaceWindowSwitcher::GetThumbnail(
    BrowserWindowInterface* window) const {
  auto it = state_.find(window);
  return it == state_.end() ? gfx::ImageSkia() : it->second.thumbnail;
}

void SpaceWindowSwitcher::SetThumbnail(BrowserWindowInterface* window,
                                       gfx::ImageSkia image) {
  auto it = state_.find(window);
  if (it != state_.end()) {
    it->second.thumbnail = std::move(image);
  }
}

void SpaceWindowSwitcher::SetWillHideCallback(WillHideCallback callback) {
  will_hide_callback_ = std::move(callback);
}

void SpaceWindowSwitcher::SetAdoptionVetoCallback(
    base::RepeatingCallback<bool()> veto) {
  adoption_veto_ = std::move(veto);
}

base::CallbackListSubscription SpaceWindowSwitcher::RegisterOnChanged(
    base::RepeatingClosure callback) {
  return change_callbacks_.Add(std::move(callback));
}

void SpaceWindowSwitcher::NotifyChanged() {
  change_callbacks_.Notify();
}

void SpaceWindowSwitcher::OnBrowserCreated(BrowserWindowInterface* browser) {
  if (!IsEligible(browser)) {
    return;
  }
  Track(browser);
  // Restored and newly opened windows may be shown without activation; settle
  // on one visible Space once the creating task has finished.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&SpaceWindowSwitcher::EnforceSingleVisibleSpace,
                     weak_ptr_factory_.GetWeakPtr(),
                     /*restore_finished=*/false));
  ScheduleSettleCheck();
}

void SpaceWindowSwitcher::OnBrowserActivated(BrowserWindowInterface* browser) {
  if (switching_ || !IsSpace(browser) || browser->IsDeleteScheduled() ||
      (adoption_veto_ && adoption_veto_.Run())) {
    return;
  }
  if (!browser->IsActive()) {
    return;
  }
  if (SessionRestore::IsRestoring(browser->GetProfile())) {
    // Session restore shows every restored window and activates the session's
    // last active one at the end. Hiding windows in between would hide that
    // window before it is activated (activating a hidden window does nothing
    // on X11), so only remember the most recently activated Space; the settle
    // check after the restore hides the others.
    visible_space_ = browser;
    MarkUsed(browser);
    return;
  }
  // Activation notifications are delivered after the activation happened, so
  // one can arrive for a window that Adopt() has hidden in the meantime to
  // make another Space visible. That one is stale: adopting the hidden window
  // would hide the visible Space and queue a stale notification for it in
  // turn, swapping the two back and forth without end. A hidden Space only
  // becomes the visible Space through SwitchTo(), CreateSpace() or by being
  // shown.
  if (state_.at(browser).hidden_by_adopt && !IsOnScreen(browser)) {
    return;
  }
  if (browser == visible_space_) {
    MarkUsed(browser);
    return;
  }
  Adopt(browser, /*match_frame=*/IsOnScreen(visible_space_));
}

void SpaceWindowSwitcher::OnBrowserClosed(BrowserWindowInterface* browser) {
  agent_acting_.erase(browser);
  agent_drawing_.erase(browser);
  auto it = state_.find(browser);
  if (it == state_.end()) {
    return;
  }
  const bool was_visible = browser == visible_space_;
  // Release capture holds before the window's tabs go away.
  it->second.live_holds.clear();
  state_.erase(it);
  closing_confirmations_.erase(browser);
  std::erase(order_, browser);
  if (was_visible) {
    visible_space_ = nullptr;
  }
  NotifyChanged();
  SyncThumbnailRefreshTimer();
  if (!was_visible || browser_shutdown::IsTryingToQuit() ||
      browser_shutdown::HasShutdownStarted()) {
    return;
  }
  // Reveal the most recently used Space where the closed one was.
  const gfx::Rect frame =
      browser->GetWindow() ? browser->GetWindow()->GetBounds() : gfx::Rect();
  for (BrowserWindowInterface* window : GetSpacesByRecency()) {
    if (window->IsDeleteScheduled() || !window->GetWindow() ||
        (auto_reveal_ && !auto_reveal_.Run(window))) {
      continue;
    }
    base::AutoReset<bool> switching(&switching_, true);
    if (!frame.IsEmpty() && !IsOnScreen(window)) {
      window->GetWindow()->SetBounds(frame);
    }
    window->GetWindow()->Show();
    window->GetWindow()->Activate();
    state_[window].hidden_by_adopt = false;
    visible_space_ = window;
    MarkUsed(window);
    UpdateKeepLive();
    NotifyChanged();
    return;
  }
}

void SpaceWindowSwitcher::SetKeepLiveCallback(KeepLiveCallback callback) {
  keep_live_ = std::move(callback);
  UpdateKeepLive();
}

bool SpaceWindowSwitcher::IsKeptLive(BrowserWindowInterface* window) const {
  auto it = state_.find(window);
  return it != state_.end() && !it->second.live_holds.empty();
}

void SpaceWindowSwitcher::UpdateKeepLive() {
  bool any_kept_live = false;
  for (auto& [window, state] : state_) {
    const bool keep = keep_live_ && !window->IsDeleteScheduled() &&
                      window->GetWindow() && !IsOnScreen(window) &&
                      keep_live_.Run(window);
    if (!keep) {
      state.live_holds.clear();
      // No more frames flow for this Space; stop any background capture and
      // park its compositor again. A Space also stops being kept live when it
      // becomes on-screen (a switch adopted it); its compositor then belongs
      // to the visible widget and must not be parked here, or the freshly
      // shown window would stay blank with nothing to re-wake it.
      if (state.thumbnail_capture_in_flight) {
        state.thumbnail_capturer.reset();
        state.thumbnail_capture_in_flight = false;
        Park(window);
      }
      continue;
    }
    any_kept_live = true;
    TabListInterface* tabs = TabListInterface::From(window);
    if (!tabs) {
      continue;
    }
    std::map<content::WebContents*, base::ScopedClosureRunner> holds;
    for (int i = 0; i < tabs->GetTabCount(); ++i) {
      tabs::TabInterface* tab = tabs->GetTab(i);
      content::WebContents* contents = tab ? tab->GetContents() : nullptr;
      if (!contents) {
        continue;
      }
      auto existing = state.live_holds.find(contents);
      if (existing != state.live_holds.end()) {
        holds.emplace(contents, std::move(existing->second));
      } else {
        // Rendered as if visible, so the page and its frames stay current.
        holds.emplace(contents, contents->IncrementCapturerCount(
                                    gfx::Size(), /*stay_hidden=*/false,
                                    /*stay_awake=*/true,
                                    /*is_activity=*/false));
      }
    }
    // Holds of tabs that left the window are released here.
    state.live_holds = std::move(holds);
  }
  if (any_kept_live && !keep_live_timer_.IsRunning()) {
    keep_live_timer_.Start(FROM_HERE, kKeepLiveRefresh,
                           base::BindRepeating(
                               &SpaceWindowSwitcher::UpdateKeepLive,
                               base::Unretained(this)));
  } else if (!any_kept_live) {
    keep_live_timer_.Stop();
  }
  SyncThumbnailRefreshTimer();
}

bool SpaceWindowSwitcher::IsThumbnailRefreshEligible(
    BrowserWindowInterface* window) const {
  // Only a hidden Space that keeps rendering has visible-for-capture content;
  // ordinary hidden Spaces are never woken for a capture.
  return IsSpace(window) && !window->IsDeleteScheduled() &&
         window->GetWindow() && !IsOnScreen(window) && IsKeptLive(window);
}

void SpaceWindowSwitcher::SetThumbnailRefreshIntervalForTesting(
    base::TimeDelta interval) {
  if (!interval.is_positive()) {
    return;
  }
  thumbnail_refresh_interval_ = interval;
  if (thumbnail_refresh_timer_.IsRunning()) {
    thumbnail_refresh_timer_.Start(
        FROM_HERE, thumbnail_refresh_interval_,
        base::BindRepeating(&SpaceWindowSwitcher::RefreshDueThumbnails,
                            base::Unretained(this)));
  }
}

void SpaceWindowSwitcher::SyncThumbnailRefreshTimer() {
  bool any_eligible = false;
  for (const auto& [window, state] : state_) {
    any_eligible |= IsThumbnailRefreshEligible(window);
  }
  if (any_eligible && !thumbnail_refresh_timer_.IsRunning()) {
    thumbnail_refresh_timer_.Start(
        FROM_HERE, thumbnail_refresh_interval_,
        base::BindRepeating(&SpaceWindowSwitcher::RefreshDueThumbnails,
                            base::Unretained(this)));
  } else if (!any_eligible) {
    thumbnail_refresh_timer_.Stop();
  }
}

void SpaceWindowSwitcher::RefreshDueThumbnails() {
  const base::TimeTicks now = base::TimeTicks::Now();
  bool any_eligible = false;
  for (auto& [window, state] : state_) {
    if (!IsThumbnailRefreshEligible(window)) {
      continue;
    }
    any_eligible = true;
    if (state.thumbnail_capture_in_flight) {
      // Watchdog: a renderer that never hands over a frame leaves the Space
      // awake; abandon the capture and park it again. Only a Space that is
      // still hidden may be parked: one that became on-screen mid-capture has
      // its compositor owned by the visible widget.
      if (now - state.last_thumbnail_refresh > kThumbnailCaptureWatchdog) {
        state.thumbnail_capturer.reset();
        state.thumbnail_capture_in_flight = false;
        Park(window);
      }
      continue;
    }
    if (!state.last_thumbnail_refresh.is_null() &&
        now - state.last_thumbnail_refresh < thumbnail_refresh_interval_) {
      continue;
    }
    RefreshThumbnail(window);
  }
  if (!any_eligible) {
    thumbnail_refresh_timer_.Stop();
  }
}

int SpaceWindowSwitcher::thumbnail_refresh_updates_for_testing(
    BrowserWindowInterface* window) {
  auto it = state_.find(window);
  return it == state_.end() ? 0 : it->second.thumbnail_refresh_updates;
}

void SpaceWindowSwitcher::SetThumbnailCaptureInFlightForTesting(
    BrowserWindowInterface* window,
    bool in_flight) {
  auto it = state_.find(window);
  if (it != state_.end()) {
    it->second.thumbnail_capture_in_flight = in_flight;
  }
}

bool SpaceWindowSwitcher::is_thumbnail_capture_in_flight_for_testing(
    BrowserWindowInterface* window) const {
  auto it = state_.find(window);
  return it != state_.end() && it->second.thumbnail_capture_in_flight;
}

void SpaceWindowSwitcher::RefreshThumbnail(BrowserWindowInterface* window) {
  auto it = state_.find(window);
  if (it == state_.end() || it->second.thumbnail_capture_in_flight) {
    return;
  }
  tabs::TabInterface* tab = window->GetActiveTabInterface();
  content::WebContents* contents = tab ? tab->GetContents() : nullptr;
  content::RenderWidgetHostView* view =
      contents ? contents->GetRenderWidgetHostView() : nullptr;
  const gfx::Size source_size = view ? view->GetViewBounds().size() : gfx::Size();
  if (!view || source_size.IsEmpty()) {
    return;
  }
  // The window is hidden, so its window-level frame is gone; only the
  // still-live renderer surface paints (the keep-live capture hold keeps it
  // current). Capture straight from there, one frame, then stop.
  gfx::Size target_size = gfx::ScaleToRoundedSize(source_size,
                                                  view->GetDeviceScaleFactor());
  if (target_size.width() > kMaxThumbnailWidthPx) {
    target_size = gfx::Size(
        kMaxThumbnailWidthPx,
        std::max(1, target_size.height() * kMaxThumbnailWidthPx /
                        target_size.width()));
  }
  // A hidden native window parks the Space's compositor; wake it so the
  // still-live renderer surface can produce a frame for the capture.
  // Wayland also needs frame acknowledgements while unmapped. Share
  // the agent's drawing hold for the lifetime of this capture.
  if (agent_drawing_callback_ && !agent_drawing_.contains(window)) {
    agent_drawing_callback_.Run(window, true);
  }
  if (wake_callback_) {
    wake_callback_.Run(window, true);
  }
  ++thumbnail_refresh_attempts_;
  it->second.thumbnail_capture_in_flight = true;
  it->second.last_thumbnail_refresh = base::TimeTicks::Now();
  it->second.thumbnail_capturer =
      std::make_unique<BackgroundThumbnailVideoCapturer>(
          contents,
          base::BindRepeating(&SpaceWindowSwitcher::OnThumbnailFrame,
                              weak_ptr_factory_.GetWeakPtr(),
                              window->GetWeakPtr()));
  ThumbnailCaptureInfo capture_info;
  capture_info.source_size = source_size;
  capture_info.copy_rect = gfx::Rect(source_size);
  capture_info.target_size = target_size;
  it->second.thumbnail_capturer->Start(capture_info);
  // Idle hidden pages have not painted since capture began; ask for a frame so
  // the refresh does not wait for the page to animate.
  it->second.thumbnail_capturer->RequestRefreshFrame();
}

void SpaceWindowSwitcher::OnThumbnailFrame(
    base::WeakPtr<BrowserWindowInterface> window,
    const SkBitmap& bitmap,
    uint64_t frame_id) {
  if (!window) {
    return;
  }
  auto it = state_.find(window.get());
  if (it == state_.end()) {
    return;
  }
  // This runs inside the capturer's own frame callback; move the capturer out
  // and destroy it from a posted task instead of tearing down its mojo
  // receiver in place.
  std::unique_ptr<BackgroundThumbnailVideoCapturer> finished_capturer =
      std::move(it->second.thumbnail_capturer);
  it->second.thumbnail_capture_in_flight = false;
  if (!bitmap.drawsNothing()) {
    // The capturer's bitmap shares its pixels with the capture shared-memory
    // mapping; keeping that reference would pin one mapping per hidden Space.
    // Store a deep copy so the cache owns its pixels.
    SkBitmap frame;
    if (frame.tryAllocPixels(bitmap.info())) {
      bitmap.readPixels(frame.pixmap());
      frame.setImmutable();
      ++it->second.thumbnail_refresh_updates;
      it->second.thumbnail = gfx::ImageSkia::CreateFromBitmap(frame, 1.0f);
      NotifyChanged();
    }
  }
  // Park the compositor again; the Space only paints around its captures.
  Park(window.get());
  // Destroy the capturer on a later task: this runs inside its own frame
  // callback, and tearing down its mojo receiver in place is fragile.
  base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
      FROM_HERE, std::move(finished_capturer));
}

void SpaceWindowSwitcher::Park(BrowserWindowInterface* window) {
  auto it = state_.find(window);
  if (!window || (it != state_.end() && it->second.thumbnail_capture_in_flight)) {
    return;
  }
  if (agent_drawing_callback_ && !agent_drawing_.contains(window)) {
    agent_drawing_callback_.Run(window, false);
  }
  // A window an agent holds goes on drawing: its pages may animate, and lists
  // may open, between two actions too.
  if (!IsOnScreen(window) && wake_callback_ &&
      !agent_acting_.contains(window) && !agent_drawing_.contains(window)) {
    wake_callback_.Run(window, false);
  }
}

void SpaceWindowSwitcher::SetAgentActing(BrowserWindowInterface* window,
                                         bool acting) {
  if (!window) {
    return;
  }
  if (!acting) {
    if (agent_acting_.erase(window)) {
      Park(window);
    }
    return;
  }
  agent_acting_.insert(window);
  if (!IsOnScreen(window) && wake_callback_) {
    wake_callback_.Run(window, true);
  }
}

void SpaceWindowSwitcher::SetAgentDrawingCallback(
    WakeHiddenSpaceCallback callback) {
  agent_drawing_callback_ = std::move(callback);
  if (agent_drawing_callback_) {
    for (BrowserWindowInterface* window : agent_drawing_) {
      agent_drawing_callback_.Run(window, true);
    }
  }
}

void SpaceWindowSwitcher::SetAgentDrawing(BrowserWindowInterface* window,
                                          bool held) {
  if (!window) {
    return;
  }
  if (held) {
    agent_drawing_.insert(window);
  } else if (!agent_drawing_.erase(window)) {
    return;
  }
  if (held && agent_drawing_callback_) {
    agent_drawing_callback_.Run(window, true);
  }
  if (!held) {
    Park(window);
  } else if (!IsOnScreen(window) && wake_callback_) {
    wake_callback_.Run(window, true);
  }
}

void SpaceWindowSwitcher::SetWakeHiddenSpaceCallback(
    WakeHiddenSpaceCallback callback) {
  wake_callback_ = std::move(callback);
}

void SpaceWindowSwitcher::OnSpaceTabTransferSettled(
    SpaceTabTransfer* transfer) {
  std::erase_if(tab_transfers_,
                [transfer](const std::unique_ptr<SpaceTabTransfer>& item) {
                  return item.get() == transfer;
                });
}

}  // namespace cloud_chrome::spaces
