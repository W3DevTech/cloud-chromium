// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_CONTROL_PRESENTATION_H_
#define CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_CONTROL_PRESENTATION_H_

#include <string>

#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view.h"

namespace cloud_chrome::agent_control {

// What the person asked for and the control plane has not confirmed yet. It
// keeps the bar honest in the moments between a press and the new view: a
// pressed Take over never says "you are in control".
enum class PendingRequest { kNone, kTakeover, kHandBack, kStop };

enum class PrimaryAction { kNone, kTakeOver, kHandBack };

// What the window shows for one control view. Pure data: the views draw it, the
// tests check it.
struct Presentation {
  Presentation();
  Presentation(const Presentation&);
  Presentation& operator=(const Presentation&);
  ~Presentation();

  // The bar is shown (an agent session exists).
  bool bar_visible = false;
  // The blue glow around the whole window and the agent cursor.
  bool glow_visible = false;
  bool cursor_allowed = false;
  // The headline. "You are in control" appears only for Phase::kPerson.
  std::u16string status;
  // The second line: the task name, or a note about what is happening.
  std::u16string detail;
  // The profile the Space is in, drawn after the status. Empty: not said.
  std::u16string profile;
  PrimaryAction primary = PrimaryAction::kNone;
  bool primary_enabled = false;
  bool stop_enabled = false;
  // A short sentence for screen readers when this presentation replaces another.
  std::u16string announcement;

  bool operator==(const Presentation&) const;
};

// The name of the keyboard shortcut for the bar's tooltip and its detail line.
std::u16string TakeOverShortcutText();

// `pending` is a request of this window that is on its way; `request_error` is
// the text of a request that failed, shown until the next view arrives.
Presentation Present(const ControlView& view,
                     PendingRequest pending,
                     const std::u16string& request_error);

// Cursor glide: the actor overlay's speed and bounds (1.5 DIP per millisecond,
// between 50 and 300 ms), and no glide at all with reduced motion.
base::TimeDelta GlideDuration(double distance_dip, bool reduced_motion);

// How long the agent may be held up for a cursor that is still gliding. The
// control plane enforces its own limit (450 ms); this is the longest glide.
inline constexpr base::TimeDelta kMaxGlideDuration = base::Milliseconds(300);

}  // namespace cloud_chrome::agent_control

#endif  // CHROME_BROWSER_CLOUD_CHROME_AGENT_CONTROL_CONTROL_PRESENTATION_H_
