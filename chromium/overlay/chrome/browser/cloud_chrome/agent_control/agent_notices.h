// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_NOTICES_H_
#define CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_NOTICES_H_

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "base/callback_list.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"

class BrowserWindowInterface;

namespace cloud_chrome::agent_control {

// An agent's Space that needs the person.
struct PersonNeed {
  enum class Kind {
    // The agent asked them to take over.
    kAsked,
    // A returning agent waits for them to press Hand back.
    kContinue,
  };

  PersonNeed();
  PersonNeed(const PersonNeed&);
  PersonNeed& operator=(const PersonNeed&);
  ~PersonNeed();

  std::string space_id;
  raw_ptr<BrowserWindowInterface> window = nullptr;
  // The person's profile it is in. Empty: a temporary one of its own.
  base::FilePath shared_profile;
  // What the agent said, cleaned and untrusted; only for kAsked.
  std::u16string reason;
  Kind kind = Kind::kAsked;
  // Dismissed or opened: only the dot remains.
  bool seen = false;
  bool announced = false;
  uint64_t order = 0;
};

// An agent's Space in which work just started.
struct StartedSpace {
  std::string space_id;
  raw_ptr<BrowserWindowInterface> window = nullptr;
  base::FilePath shared_profile;
  bool continued = false;
};

// What the person is told about agents' Spaces, without any view: which needs
// are open and which starts are fresh, and which window says so. Exactly one
// window does at any time, the one on screen, and never about the Space it
// shows: that Space's control bar says it.
class AgentNotices {
 public:
  // The window on screen and the id of the Space it shows; null when none is.
  using ShownSpace = base::RepeatingCallback<
      std::pair<BrowserWindowInterface*, std::string>()>;

  // Starts are gathered this long, then shown for this long.
  static constexpr base::TimeDelta kGather = base::Seconds(1);
  static constexpr base::TimeDelta kStartShown = base::Seconds(4);
  // Within this time nothing is said again about the same Space.
  static constexpr base::TimeDelta kNoRepeat = base::Minutes(10);

  explicit AgentNotices(ShownSpace shown_space);
  AgentNotices(const AgentNotices&) = delete;
  AgentNotices& operator=(const AgentNotices&) = delete;
  ~AgentNotices();

  void AgentStarted(StartedSpace space);
  // Takes over `need`'s Space, what was said and whether it is new.
  void SetNeedsPerson(PersonNeed need);
  // `handed_back`: the person answered, so a later need is news again.
  void ClearNeedsPerson(const std::string& space_id, bool handed_back);
  void SpaceClosed(const std::string& space_id);
  void MarkSeen(const std::string& space_id);
  // Another Space is on screen now.
  void OnShownSpaceChanged();
  // A name that a notice shows may have changed.
  void Refresh();

  // The unseen needs `window` shows, newest first.
  std::vector<PersonNeed> Cards(BrowserWindowInterface* window) const;
  // Every unresolved need `window` marks, newest first.
  std::vector<PersonNeed> Dots(BrowserWindowInterface* window) const;
  // The starts `window` says now.
  std::vector<StartedSpace> StartLine(BrowserWindowInterface* window) const;
  // Changes with every new start line.
  uint64_t start_line_serial() const { return line_serial_; }
  // Forgets the starts shown or about to be: the window that would say them
  // cannot. Tells nobody, as no other window says them.
  void DropStartLine();

  // True once per need, and once per start line: for screen readers, which
  // hear it again neither on another window nor after a layout.
  bool TakeAnnouncement(const std::string& space_id);
  bool TakeStartAnnouncement();

  [[nodiscard]] base::CallbackListSubscription RegisterOnChanged(
      base::RepeatingClosure callback);

 private:
  std::vector<PersonNeed> NeedsFor(BrowserWindowInterface* window,
                                   bool unseen_only) const;
  void PublishStarts();
  void ExpireStarts();
  void Notify();

  ShownSpace shown_space_;
  std::map<std::string, PersonNeed> needs_;
  std::vector<StartedSpace> gathering_;
  std::vector<StartedSpace> line_;
  std::map<std::string, base::TimeTicks> last_start_notice_;
  std::map<std::string, base::TimeTicks> last_card_;
  uint64_t next_order_ = 0;
  uint64_t line_serial_ = 0;
  bool line_announced_ = false;
  base::OneShotTimer gather_timer_;
  base::OneShotTimer expiry_timer_;
  base::RepeatingClosureList changed_;
};

}  // namespace cloud_chrome::agent_control

#endif  // CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_AGENT_NOTICES_H_
