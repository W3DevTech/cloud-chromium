// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_HELPER_H_
#define CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_HELPER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_session.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_history.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_input_queue.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"
#include "chrome/browser/cloud_chrome/machines/machine_viewer_socket.h"
#include "chrome/browser/ui/webui/cloud_tab/cloud_tab.mojom.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"

class Profile;

namespace cloud_chrome::cloud_tabs {

inline constexpr char kCloudTabHost[] = "cloud-tab";
inline constexpr char kCloudTabUrl[] = "chrome-untrusted://cloud-tab/";

class CloudTabService;

// One tab's life in the cloud: the move, the swap to the drawing page, keeping
// the tab's history, address and title equal to the cloud page's, passing the
// person's input on, and bringing the tab back.
//
// The address bar is written here only, from the worker's answers.
class CloudTabHelper : public content::WebContentsObserver,
                       public content::WebContentsUserData<CloudTabHelper>,
                       public cloud_tab::mojom::PageHandler,
                       public machines::MachineRegistry::Observer,
                       public machines::MachineViewer::Delegate {
 public:
  // `error` is empty when the tab is now in the cloud.
  using MoveCallback = base::OnceCallback<void(const std::string& error)>;

  enum class State {
    kLocal,
    kAsking,    // Waiting for the person: typed text would not move.
    kStarting,  // Waiting for the cloud browser; the local page is untouched.
    kOpening,   // The cloud page is loading.
    kSwapping,  // The tab is navigating to the drawing page.
    kCloud,     // Moved. Suspended while the tab shows a local page.
    kRestored,  // A restored cloud tab that has not been continued.
    kFailed,
  };

  // Shortened by tests.
  struct Timing {
    base::TimeDelta hidden_pause = base::Seconds(30);
    base::TimeDelta idle_pause = base::Minutes(10);
    base::TimeDelta reconnect = base::Seconds(180);
  };
  static Timing& timing();

  ~CloudTabHelper() override;

  // A website that may be moved to `machine_id`: the computer may be used, and
  // the address means the same there, with no credentials in it.
  static bool CanMove(Profile* profile,
                      const GURL& url,
                      const std::string& machine_id);
  // A website a tab that already runs on `machine_id` may open there. An own
  // computer also opens its own local addresses, such as a development server.
  static bool CanOpen(Profile* profile,
                      const GURL& url,
                      const std::string& machine_id);
  // Whether what `contents` shows runs on an own computer, or is about to.
  static bool RunsOnOwnComputer(content::WebContents* contents);

  void Move(MoveCallback callback);
  // "Move anyway", while kAsking.
  void ConfirmMove();
  // Before the swap only; the local page stays as it is.
  void CancelMove();
  // Loads the cloud page's address here and closes the cloud page. An address
  // that only works on an own computer does not load here: the last one before
  // it that does, or a new tab.
  void BringBack() override;
  // What to say before BringBack() when it cannot load the address; else empty.
  std::string BringBackNote() const;
  // `text` for a card or a bubble, with BringBackNote() after it.
  std::string WithBringBackNote(const std::string& text) const;
  // Continue, Try again, or a paused tab clicked.
  void Resume() override;
  // The account or the setting no longer allows this cloud page.
  void Disconnect(const std::string& reason);

  // A tab another cloud page opened; `page_id` is already open.
  void Adopt(const std::string& page_id, const GURL& url);

  // An address the person gives a live cloud tab goes to the cloud, and so does
  // one that only works on the tab's own computer, which is reached again
  // first. True when the navigation must not happen here.
  bool TakeNavigation(content::NavigationHandle* handle);

  // True while the tab shows the cloud page.
  bool showing_cloud() const {
    return showing_ && (state_ == State::kCloud || state_ == State::kRestored);
  }
  bool moving() const {
    return state_ == State::kStarting || state_ == State::kOpening ||
           state_ == State::kSwapping;
  }
  bool paused() const { return paused_; }
  bool lost() const { return lost_; }
  State state() const { return state_; }
  // The computer this tab runs on: the hosted cloud or an own one.
  const std::string& machine_id() const { return machine_id_; }
  // What the tab's accessible name ends with while it runs elsewhere.
  std::string AccessibleSuffix() const;
  // Before a move or Adopt(). What an earlier move left on another computer is
  // given up first.
  void set_machine_id(const std::string& id);
  // The computer the tab menu's one item, or its submenu, named.
  const std::string& offered_machine_id() const { return offered_machine_id_; }
  void set_offered_machine_id(const std::string& id) {
    offered_machine_id_ = id;
  }
  const std::string& error() const { return error_; }
  // Empty until the first move.
  const std::string& cloud_tab_id() const { return cloud_tab_id_; }
  const std::string& page_id() const { return page_id_; }
  // The picture socket of a tab on an own computer, or null.
  const machines::MachineViewer* viewer_for_testing() const {
    return viewer_.get();
  }

  base::WeakPtr<CloudTabHelper> weak_ptr() {
    return weak_factory_.GetWeakPtr();
  }

  // Runs after every change of the above.
  base::CallbackListSubscription AddStateCallback(
      base::RepeatingClosure callback);

  // From the drawing page.
  void BindPage(mojo::PendingRemote<cloud_tab::mojom::Page> page,
                mojo::PendingReceiver<cloud_tab::mojom::PageHandler> handler);

  // cloud_tab::mojom::PageHandler:
  void SetViewport(int32_t width,
                   int32_t height,
                   double device_scale_factor) override;
  void RequestStream() override;
  void SendInput(
      std::vector<cloud_tab::mojom::InputEventPtr> events) override;
  void CopySelection(bool cut) override;
  void Paste(const std::string& text) override;
  void AnswerDialog(const std::string& dialog_id,
                    bool accept,
                    const std::string& text) override;

 private:
  friend content::WebContentsUserData<CloudTabHelper>;
  using StateCallback =
      base::OnceCallback<void(int attempt, CloudSession::Reply reply)>;

  explicit CloudTabHelper(content::WebContents* contents);

  // machines::MachineViewer::Delegate:
  void RequestViewerTicket() override;
  void ShowViewerFrame(std::vector<uint8_t> frame,
                       base::OnceClosure shown) override;

  // The session with this tab's computer, or null.
  CloudSession* Session() const;
  bool OnOwnComputer() const;
  // This tab's own computer is not paired any more.
  bool ComputerRemoved() const;
  // `hosted`, or for a tab on an own computer `own` with its name for "$1".
  std::string Text(std::string_view hosted, std::string_view own) const;

  // machines::MachineRegistry::Observer:
  void OnMachinePaired(const std::string& id) override;
  void OnMachineRemoved(const std::string& id) override;
  void OnMachinesChanged() override;
  void OnMachineRegistryDestroyed() override;

  // content::WebContentsObserver:
  void DidFinishNavigation(content::NavigationHandle* handle) override;
  void DidStopLoading() override;
  void TitleWasSet(content::NavigationEntry* entry) override;
  void BeforeUnloadDialogCancelled() override;
  void OnVisibilityChanged(content::Visibility visibility) override;

  void SendCommand(const std::string& route,
                   const std::string& method,
                   base::DictValue params,
                   base::TimeDelta timeout,
                   StateCallback callback);
  // A command never sent twice, about the document on screen unless
  // `generation` is empty.
  void SendOnce(const std::string& method,
                base::DictValue params,
                std::optional<int> generation,
                StateCallback callback);

  // The move, in order.
  void Start();
  void OnReady(int attempt, const std::string& error);
  void OnPageCreated(CloudSession::Reply reply);
  void OnFirstState(int attempt, CloudSession::Reply reply);
  void Resize(int width, int height, double scale, StateCallback callback);
  void OnSized(int attempt, CloudSession::Reply reply);
  void AwaitDocument();
  void OnDocumentState(int attempt, CloudSession::Reply reply);
  void OnLocalPageChanged(int attempt, CloudSession::Reply reply);
  void Swap(const base::DictValue& state);
  void FailMove(const std::string& error);
  void ClosePage();
  // CanMove() and CanOpen() for this tab's computer.
  bool CanMoveHere(const GURL& url) const;
  bool CanOpenHere(const GURL& url) const;
  bool HasTypedText() const;

  // Continuing a restored, duplicated or lost tab: its saved cloud page, or a
  // new one at the address shown.
  void Continue();
  void OnContinueReady(int attempt, const std::string& error);
  void OnContinueState(int attempt, CloudSession::Reply reply);
  void CreateAgain();
  void OnCreatedAgain(int attempt, CloudSession::Reply reply);
  void Attach();
  // Takes over a restored, reopened or duplicated entry of a cloud tab.
  bool Restore();

  // Following the cloud page after the swap.
  void Poll();
  // Says so when the session has to be connected again meanwhile.
  void CheckConnection();
  void OnState(int attempt, CloudSession::Reply reply);
  // False when the state could not be used yet; it is asked for again soon.
  bool Apply(const base::DictValue& state);
  void ApplyDetails(const base::DictValue& state);
  void ApplyOpened(const base::DictValue& state);
  void ShowDialog();
  // The cloud page no longer exists, as after its own window.close().
  void OnPageGone();
  void ApplyDownloads(const base::DictValue& state);
  void Navigate(base::DictValue params);
  // The person did something that may lead the page elsewhere.
  void NoteAction();
  // Whether the page may move this tab to a new entry or another one it has.
  bool MayMove() const;
  void OnNavigated(int entry_number, CloudSession::Reply reply);
  void OnStream(const std::string& page_id, CloudSession::Reply reply);
  void OnUserMovedTo(int number);
  // Bringing the tab back did not happen.
  void StayInCloud();
  void DeleteCloudEntries();
  void Suspend();
  void Pause();
  void Unpause();
  void Lose(const std::string& reason);
  void FinishBringBack(const std::string& cloud_tab_id);

  // Input.
  bool Interactive() const;
  bool Focused() const;
  void Queue(base::DictValue event);
  void PumpInput();
  void SendEvents(base::ListValue events);
  void OnInputSent(int attempt, CloudSession::Reply reply);
  void KeepHeld();
  void DropInput();
  void SendCopy(bool cut);
  void OnCopied(bool cut, int attempt, CloudSession::Reply reply);
  void RestartIdleTimer();

  CloudTabService* Service() const;
  // Saves which cloud page this tab shows.
  void Remember();
  // Gives up the cloud tab ID; its page closes unless a tab takes it back.
  void Release();

  GURL InternalUrl(int number) const;
  // The number of an entry of this tab's cloud page, or 0.
  int NumberOf(const GURL& url) const;
  void Load(int number, bool replace);
  // Writes the current entry's address and title onto the committed entry.
  void Present();
  // True when the tab shows the entry the cloud page is at.
  bool AtCurrentEntry() const;
  // Navigates the tab to an entry it already has, if it still has it.
  bool GoToEntry(int number);
  // Lets the page draw the cloud document, but only under its own address.
  void AnnounceDocument();
  // What is over the picture, and whether it is live.
  void ShowCard(cloud_tab::mojom::CardKind kind, const std::string& text);
  // Also what removes a notice whose time is over.
  void HideCard();
  // The picture is wanted.
  bool Live() const;
  void SetLive();
  void Changed();

  const raw_ptr<Profile> profile_;
  std::string machine_id_ = "hosted";
  std::string offered_machine_id_;
  // The picture from an own computer, while there is one.
  std::unique_ptr<machines::MachineViewer> viewer_;
  State state_ = State::kLocal;
  // Raised by each move, cancel, suspension and history move; late answers
  // carry an older one and are dropped.
  int attempt_ = 0;
  std::string error_;
  MoveCallback move_callback_;
  std::string cloud_tab_id_;
  std::string page_id_;
  GURL moving_url_;
  base::TimeTicks opening_deadline_;
  // The person said that typed text may stay behind.
  bool confirmed_ = false;

  CloudTabHistory history_;
  // An address to open once the tab's computer is reached again.
  GURL pending_url_;
  bool showing_ = false;
  bool paused_ = false;
  bool lost_ = false;
  bool connecting_ = false;
  bool bringing_back_ = false;
  // Opened by another cloud page, which such a page may close by itself.
  bool child_ = false;
  // The connection on which the cloud page was last seen.
  int seen_connection_ = 0;
  // A duplicate continues as soon as its own page connects.
  bool continue_on_bind_ = false;
  // The entry this helper is navigating the tab to, so that its commit is not
  // taken for the person's.
  int expected_ = 0;
  // After the person moved through history, states from before the cloud
  // followed are ignored: until `hold_target_` (or anything but
  // `hold_previous_`) is current, or the hold times out.
  int hold_target_ = 0;
  int hold_previous_ = 0;
  base::TimeTicks hold_until_;

  int revision_ = 0;
  // The document `history_`'s current entry is about; -1 when not known.
  int document_generation_ = -1;
  int viewport_revision_ = 0;
  int surface_revision_ = 0;
  cloud_tab::mojom::CardKind card_kind_ = cloud_tab::mojom::CardKind::kNone;
  std::string card_;
  // Shown for a while instead of no card.
  std::string notice_;
  base::OneShotTimer notice_timer_;
  // Downloads the cloud page reported; -1 before its first state.
  int downloads_ = -1;
  std::string cursor_;
  bool editable_ = false;
  base::DictValue dialog_;
  base::TimeTicks polled_at_;
  int poll_failures_ = 0;
  base::TimeTicks reconnect_until_;
  // The page asked for a ticket and has none; it is sent once reconnected.
  bool stream_wanted_ = false;
  bool stream_requested_ = false;
  // The page area as last reported; a restarted worker has to be told again.
  gfx::Size viewport_;
  double viewport_scale_ = 1.0;
  base::OneShotTimer timer_;
  // Runs while a state request is waiting for its answer.
  base::RepeatingTimer reconnect_timer_;

  CloudTabInputQueue input_;
  bool input_in_flight_ = false;
  int input_seq_ = 0;
  int held_buttons_ = 0;
  // The last click or key in the page, and how many tabs it may still open.
  base::TimeTicks open_input_;
  int opens_left_ = 0;
  // The last thing the person did there, and how often it may still move the tab.
  base::TimeTicks acted_at_;
  int entries_left_ = 0;
  base::OneShotTimer keep_alive_timer_;
  base::OneShotTimer hidden_timer_;
  base::OneShotTimer idle_timer_;

  // New tabs the cloud page reported that have been dealt with.
  std::set<std::string> seen_opens_;  // At most as many as one state lists.
  std::vector<std::string> open_acks_;

  base::RepeatingClosureList state_callbacks_;

  mojo::Receiver<cloud_tab::mojom::PageHandler> receiver_{this};
  mojo::Remote<cloud_tab::mojom::Page> page_;
  base::ScopedObservation<machines::MachineRegistry,
                          machines::MachineRegistry::Observer>
      registry_{this};

  base::WeakPtrFactory<CloudTabHelper> weak_factory_{this};

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

}  // namespace cloud_chrome::cloud_tabs

#endif  // CHROME_BROWSER_CLOUD_CHROME_CLOUD_TABS_CLOUD_TAB_HELPER_H_
