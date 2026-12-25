// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_WINDOW_SWITCHER_H_
#define CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_WINDOW_SWITCHER_H_

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback_helpers.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/image/image_skia.h"

class BrowserWindowInterface;
class BackgroundThumbnailVideoCapturer;
class Profile;
class SkBitmap;

namespace content {
class NavigationHandle;
class WebContents;
}

namespace tabs {
class TabInterface;
}

namespace cloud_chrome::spaces {

// Background thumbnail refresh cadence (spaces layout spec §3): a hidden Space
// that keeps rendering is re-captured at most once every 30 s.
inline constexpr base::TimeDelta kSpaceThumbnailRefreshInterval =
    base::Seconds(30);

// Space layout window model (Labs -> Cloud browsing).
//
// A Space is one normal tabbed browser window owned by one profile; a profile
// may own any number of Spaces. Exactly one Space window is on screen at a
// time. Switching gives the target window the current window's frame, shows
// and activates it, then hides the previous one, so the swap reads as one
// window. Hidden Space windows stay alive with their tabs.
//
// Any Space window that becomes active (Cmd/Ctrl+N, session restore, a Dock
// click) is adopted the same way, so new and restored windows never stack.
class SpaceWindowSwitcher : public BrowserCollectionObserver {
 public:
  using CreateCallback = base::OnceCallback<void(BrowserWindowInterface*)>;
  using EligibilityCallback =
      base::RepeatingCallback<bool(BrowserWindowInterface*)>;

  SpaceWindowSwitcher();
  SpaceWindowSwitcher(const SpaceWindowSwitcher&) = delete;
  SpaceWindowSwitcher& operator=(const SpaceWindowSwitcher&) = delete;
  ~SpaceWindowSwitcher() override;

  // Default eligibility: normal tabbed windows whose profile has the Space
  // layout enabled. Tests may narrow it.
  static bool IsEligibleWindow(BrowserWindowInterface* window);
  void SetEligibilityForTesting(EligibilityCallback eligibility);

  // Space windows in creation order (the overview order). ReorderSpace
  // moves a window within it, which is also the Alt+S cycle order.
  std::vector<BrowserWindowInterface*> GetSpaces() const;
  bool IsSpace(BrowserWindowInterface* window) const;
  // The Space window currently on screen, if any.
  BrowserWindowInterface* visible_space() const { return visible_space_; }
  // Most recently used first.
  std::vector<BrowserWindowInterface*> GetSpacesByRecency() const;

  // Spaces overview edit mode (spec, unconfirmed defaults "drag to reorder"):
  // moves `window` to `new_index` in the Space order; `new_index` is clamped
  // and unknown windows are ignored. Session-lifetime only: the order resets
  // when the process ends.
  void ReorderSpace(BrowserWindowInterface* window, size_t new_index);

  // The Space window whose tab list holds `contents`, or null.
  BrowserWindowInterface* GetSpaceForWebContents(
      content::WebContents* contents) const;

  // Spaces overview tab drop onto another profile's Space tile (spaces layout
  // spec §5: "moving a tab to another Space ... reuses the existing
  // tab-transfer path"). The transfer reopens only the URL in the target
  // Space - no page state, JavaScript state or login migrates - and the
  // source tab closes only after the target confirms the page (a committed
  // navigation to the same URL); every failure and any source-tab navigation
  // since the drop leaves the source tab open. The same-profile move is a
  // plain tab move done by the drag target that owns the tab.
  void TransferTabToSpace(BrowserWindowInterface* source,
                          BrowserWindowInterface* target,
                          content::WebContents* contents);

  // Swaps `target` in at the frame of the visible Space. No-op for a window
  // that is not a Space or is already visible.
  void SwitchTo(BrowserWindowInterface* target);

  struct CreateOptions {
    // False: the window stays hidden until it is switched to. Onboarding does
    // this for the person's own Spaces, which session restore keeps.
    bool show = true;
    // The window is an agent's, which the person may never look at: it is not
    // shown whatever `show` says, takes no focus, is not part of session
    // restore and is marked so (see WasOpenedHidden()).
    bool for_agent = false;
    // The frame of an agent's window, so that its pages have a size.
    gfx::Rect bounds;
  };

  // Opens a new Space window for `profile` with one new tab and switches to
  // it, unless `options` say not to show it. `callback` receives the window,
  // or null on failure.
  void CreateSpace(Profile* profile,
                   CreateCallback callback,
                   CreateOptions options);
  void CreateSpace(Profile* profile, CreateCallback callback) {
    CreateSpace(profile, std::move(callback), CreateOptions());
  }

  // Whether `window` was opened for an agent, without being shown. Set before
  // its first tab and never cleared.
  bool WasOpenedHidden(BrowserWindowInterface* window) const;

  // Says whether a hidden Space may be shown by itself, when the Space on
  // screen closes. Without it every Space may.
  using AutoRevealCallback =
      base::RepeatingCallback<bool(BrowserWindowInterface*)>;
  void SetAutoRevealCallback(AutoRevealCallback callback);

  // Closes a Space window (and its tabs). Closing the visible Space reveals the
  // most recently used remaining one.
  void CloseSpace(BrowserWindowInterface* window);

  // Handles the Close Window command (Cmd+Shift+W / Ctrl+Shift+W /
  // IDC_CLOSE_WINDOW) for a Space window (spaces layout spec §5). A Space with
  // more than one tab asks for confirmation first; a single-tab Space and any
  // non-Space window take the stock close path. Returns true when this method
  // handled the request, false when the caller should close the window itself.
  bool RequestCloseSpace(BrowserWindowInterface* window);

  // Shows the close confirmation. Installed by the browser UI; `accept` is run
  // with true when the user chooses "Close Space" and false on Cancel. When no
  // callback is installed (or a testing response is set) no dialog is shown.
  using CloseConfirmationCallback = base::RepeatingCallback<void(
      BrowserWindowInterface* window,
      base::OnceCallback<void(bool accepted)>)>;
  void SetCloseConfirmationCallback(CloseConfirmationCallback callback);
  // Auto-answers the close confirmation instead of showing a dialog. nullopt
  // restores the real dialog.
  void SetCloseConfirmationResponseForTesting(std::optional<bool> accepted);
  int close_confirmation_count_for_testing() const {
    return close_confirmation_count_;
  }

  // Display name; "Space" unless renamed.
  std::u16string GetName(BrowserWindowInterface* window) const;
  void SetName(BrowserWindowInterface* window, std::u16string name);
  // Whether `window`'s Space was given a name (now or before a restart).
  bool HasName(BrowserWindowInterface* window) const;

  // Where names are kept between sessions. The loader returns "" for a Space
  // without a saved name; the saver gets "" to forget one. Without them names
  // live for the session only.
  using NameLoader =
      base::RepeatingCallback<std::u16string(BrowserWindowInterface*)>;
  using NameSaver = base::RepeatingCallback<void(BrowserWindowInterface*,
                                                 const std::u16string&)>;
  void SetNameStore(NameLoader loader, NameSaver saver);

  // Which Space to show once startup has restored every profile's windows.
  // `is_last` says whether a window is the Space that was on screen at the last
  // quit; `saver` is told whenever another Space comes on screen.
  using IsLastSpaceCallback =
      base::RepeatingCallback<bool(BrowserWindowInterface*)>;
  using LastSpaceSaver = base::RepeatingCallback<void(BrowserWindowInterface*)>;
  void SetLastSpaceStore(IsLastSpaceCallback is_last, LastSpaceSaver saver);

  // Last captured frame of a Space, used for overview thumbnails of hidden
  // Spaces. Empty until a frame has been captured.
  gfx::ImageSkia GetThumbnail(BrowserWindowInterface* window) const;
  void SetThumbnail(BrowserWindowInterface* window, gfx::ImageSkia image);

  // Called just before a Space is swapped away from, while it is still on
  // screen, so the presentation layer can capture its thumbnail.
  using WillHideCallback =
      base::RepeatingCallback<void(BrowserWindowInterface*)>;
  void SetWillHideCallback(WillHideCallback callback);

  // While this returns true (for example during a tab drag that creates a
  // window), activations are not adopted as Space switches.
  void SetAdoptionVetoCallback(base::RepeatingCallback<bool()> veto);

  // Decides which Spaces keep rendering while their window is hidden (Spaces
  // an agent works in, or that are paired with a cloud Space). Their tabs are
  // held as captured so the page stays live off screen.
  using KeepLiveCallback =
      base::RepeatingCallback<bool(BrowserWindowInterface*)>;
  void SetKeepLiveCallback(KeepLiveCallback callback);
  // Re-evaluates which hidden Spaces are kept live, for example after a
  // control lease changes.
  void UpdateKeepLive();
  bool IsKeptLive(BrowserWindowInterface* window) const;

  // Called around a hidden Space's background thumbnail capture: `visible`
  // wakes the Space's (otherwise parked) compositor so its still-live renderer
  // surface can produce and hand over a frame, false puts it back to sleep.
  // Installed by the browser UI.
  using WakeHiddenSpaceCallback =
      base::RepeatingCallback<void(BrowserWindowInterface* window, bool)>;
  void SetWakeHiddenSpaceCallback(WakeHiddenSpaceCallback callback);

  // While an agent's action runs in a Space that is not on screen, its
  // compositor stays awake: lists and animations need frames.
  void SetAgentActing(BrowserWindowInterface* window, bool acting);

  // Told which windows an agent holds. Their frames are answered also after
  // they were hidden, which Wayland would otherwise not do.
  void SetAgentDrawingCallback(WakeHiddenSpaceCallback callback);
  void SetAgentDrawing(BrowserWindowInterface* window, bool held);
  bool IsAgentDrawing(BrowserWindowInterface* window) const {
    return agent_drawing_.contains(window);
  }

  // Background thumbnail refresh (spaces layout spec §3): a hidden Space that
  // keeps rendering (agent/cloud) has its cached thumbnail re-captured at most
  // once per interval, straight from the still-live renderer surface. Ordinary
  // hidden Spaces are never woken for a capture. The timer stops when no Space
  // is eligible.
  void SetThumbnailRefreshIntervalForTesting(base::TimeDelta interval);
  bool is_thumbnail_refresh_running_for_testing() const {
    return thumbnail_refresh_timer_.IsRunning();
  }
  // Capture requests issued by the refresh, per the switcher.
  int thumbnail_refresh_attempts_for_testing() const {
    return thumbnail_refresh_attempts_;
  }
  // Completed refresh captures stored into the thumbnail cache, per Space.
  int thumbnail_refresh_updates_for_testing(BrowserWindowInterface* window);
  // Marks a hidden Space's background capture as in flight (or not) without
  // running one, so a test can switch to the Space while its capture is still
  // in flight and check that the now-visible window keeps its compositor.
  void SetThumbnailCaptureInFlightForTesting(BrowserWindowInterface* window,
                                             bool in_flight);
  bool is_thumbnail_capture_in_flight_for_testing(
      BrowserWindowInterface* window) const;

  [[nodiscard]] base::CallbackListSubscription RegisterOnChanged(
      base::RepeatingClosure callback);

  // BrowserCollectionObserver:
  void OnBrowserCreated(BrowserWindowInterface* browser) override;
  void OnBrowserClosed(BrowserWindowInterface* browser) override;
  void OnBrowserActivated(BrowserWindowInterface* browser) override;

 private:
  // One cross-profile tab transfer (TransferTabToSpace). Watches the destination
  // tab and closes the source tab once the target confirms the page. Owned by
  // `tab_transfers_`; settles itself through a posted task so it is never
  // destroyed inside its own observer callback.
  class SpaceTabTransfer;

  struct SpaceState {
    std::u16string name;
    gfx::ImageSkia thumbnail;
    uint64_t last_used = 0;
    // Set when Adopt() hid this window to make another Space visible, cleared
    // when the window is adopted again. A window activation reported while it
    // is set belongs to the hidden window and is stale.
    bool hidden_by_adopt = false;
    bool opened_hidden = false;
    // Capture holds on the tabs of a hidden, kept-live Space.
    std::map<content::WebContents*, base::ScopedClosureRunner> live_holds;
    // Background thumbnail refresh bookkeeping (spaces layout spec §3).
    base::TimeTicks last_thumbnail_refresh;
    bool thumbnail_capture_in_flight = false;
    int thumbnail_refresh_updates = 0;
    // Frames one hidden, still-rendering Space while its thumbnail refresh
    // runs. Stopped as soon as the first frame is stored.
    std::unique_ptr<BackgroundThumbnailVideoCapturer> thumbnail_capturer;
  };

  bool IsEligible(BrowserWindowInterface* window) const;
  void Track(BrowserWindowInterface* window);
  // Makes `target` the only visible Space window.
  void Adopt(BrowserWindowInterface* target, bool match_frame);
  // `restore_finished` is set from the session restore callback, which runs
  // while the restore object still exists.
  void EnforceSingleVisibleSpace(bool restore_finished = false);
  // True while session restore is still showing windows of a Space's profile.
  bool IsRestoringSessions() const;
  // Runs EnforceSingleVisibleSpace() once more shortly afterwards, because a
  // window can be reported shown again after Adopt() hid it (a map that was
  // requested before the hide is still in flight on X11).
  void ScheduleSettleCheck();
  void MarkUsed(BrowserWindowInterface* window);
  // Tells the last-Space store about `visible_space_`, unless the browser is
  // quitting or startup is still choosing the Space to show.
  void SaveLastSpace();
  // Counts down to EndStartupRestore() again, while startup is not over.
  void ExtendStartupRestore();
  // Startup is over: windows restored later do not bring back the last Space.
  void EndStartupRestore();
  void NotifyChanged();

  // Background thumbnail refresh (spaces layout spec §3).
  bool IsThumbnailRefreshEligible(BrowserWindowInterface* window) const;
  // Runs on the refresh timer: captures every eligible Space whose last capture
  // is at least `thumbnail_refresh_interval_` old.
  void RefreshDueThumbnails();
  // Starts/stops the refresh timer to match which Spaces are eligible.
  void SyncThumbnailRefreshTimer();
  void RefreshThumbnail(BrowserWindowInterface* window);
  void OnThumbnailFrame(base::WeakPtr<BrowserWindowInterface> window,
                        const SkBitmap& bitmap,
                        uint64_t frame_id);

  // Removes a settled SpaceTabTransfer from `tab_transfers_`.
  void OnSpaceTabTransferSettled(SpaceTabTransfer* transfer);

  std::vector<raw_ptr<BrowserWindowInterface>> order_;
  std::map<BrowserWindowInterface*, SpaceState> state_;
  // In-flight cross-profile tab transfers (TransferTabToSpace).
  std::vector<std::unique_ptr<SpaceTabTransfer>> tab_transfers_;
  raw_ptr<BrowserWindowInterface> visible_space_ = nullptr;
  uint64_t use_counter_ = 0;
  bool switching_ = false;
  bool settle_check_pending_ = false;
  EligibilityCallback eligibility_;
  WillHideCallback will_hide_callback_;
  base::RepeatingCallback<bool()> adoption_veto_;
  KeepLiveCallback keep_live_;
  AutoRevealCallback auto_reveal_;
  // Picks up tabs opened in a kept-live Space while it is hidden.
  base::RepeatingTimer keep_live_timer_;
  base::TimeDelta thumbnail_refresh_interval_ = kSpaceThumbnailRefreshInterval;
  base::RepeatingTimer thumbnail_refresh_timer_;
  int thumbnail_refresh_attempts_ = 0;
  CloseConfirmationCallback close_confirmation_callback_;
  std::optional<bool> close_confirmation_response_for_testing_;
  int close_confirmation_count_ = 0;
  std::set<raw_ptr<BrowserWindowInterface>> closing_confirmations_;
  WakeHiddenSpaceCallback wake_callback_;
  WakeHiddenSpaceCallback agent_drawing_callback_;
  std::set<raw_ptr<BrowserWindowInterface>> agent_acting_;
  // Set before the view that would be told existed.
  std::set<raw_ptr<BrowserWindowInterface>> agent_drawing_;
  // Parks a hidden Space's compositor again, unless an action runs there.
  void Park(BrowserWindowInterface* window);
  NameLoader name_loader_;
  NameSaver name_saver_;
  // Set until startup has settled or the person chose a Space.
  IsLastSpaceCallback is_last_space_;
  LastSpaceSaver last_space_saver_;
  base::OneShotTimer startup_restore_timer_;
  bool startup_restored_ = false;
  base::RepeatingClosureList change_callbacks_;
  base::ScopedObservation<GlobalBrowserCollection, BrowserCollectionObserver>
      browser_collection_observation_{this};
  base::CallbackListSubscription session_restored_subscription_;
  base::WeakPtrFactory<SpaceWindowSwitcher> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::spaces

#endif  // CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_WINDOW_SWITCHER_H_
