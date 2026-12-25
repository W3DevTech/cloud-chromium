// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/control_presentation.h"

#include <algorithm>
#include <cmath>

#include "build/build_config.h"

namespace cloud_chrome::agent_control {

namespace {

constexpr double kGlideSpeedDipPerMs = 1.5;
constexpr int kMinGlideMs = 50;
constexpr int kMaxGlideMs = 300;

}  // namespace

Presentation::Presentation() = default;
Presentation::Presentation(const Presentation&) = default;
Presentation& Presentation::operator=(const Presentation&) = default;
Presentation::~Presentation() = default;

bool Presentation::operator==(const Presentation&) const = default;

std::u16string TakeOverShortcutText() {
#if BUILDFLAG(IS_MAC)
  return u"\u2318\u21e7.";
#else
  return u"Ctrl+Shift+.";
#endif
}

Presentation Present(const ControlView& view,
                     PendingRequest pending,
                     const std::u16string& request_error) {
  Presentation result;
  if (view.phase == Phase::kNone) {
    return result;
  }
  result.bar_visible = true;
  result.glow_visible = AgentIsActive(view.phase);
  result.cursor_allowed = result.glow_visible;
  result.detail = view.task_name;
  result.profile = view.profile;
  result.stop_enabled = pending != PendingRequest::kStop;

  // A request on its way comes first: the view has not caught up yet.
  if (pending == PendingRequest::kStop) {
    result.status = u"Stopping the agent\u2026";
    result.announcement = result.status;
    return result;
  }
  if (pending == PendingRequest::kHandBack) {
    result.status = u"Handing control back\u2026";
    result.primary = PrimaryAction::kHandBack;
    result.announcement = result.status;
    return result;
  }
  if (pending == PendingRequest::kTakeover &&
      (view.phase == Phase::kAgent || view.phase == Phase::kHandedBack)) {
    result.status = u"Taking over\u2026 waiting for the agent to stop";
    result.primary = PrimaryAction::kTakeOver;
    result.announcement = result.status;
    return result;
  }

  switch (view.phase) {
    case Phase::kNone:
      break;
    case Phase::kAgent:
      result.status = u"Agent is in control";
      result.primary = PrimaryAction::kTakeOver;
      result.primary_enabled = true;
      result.announcement = u"The agent is in control of this window";
      break;
    case Phase::kTakeoverRequested:
      result.status = u"Taking over\u2026 waiting for the agent to stop";
      result.primary = PrimaryAction::kTakeOver;
      result.announcement = result.status;
      break;
    case Phase::kClickInFlight:
      result.status = u"Taking over\u2026 the agent's click is still finishing";
      result.primary = PrimaryAction::kTakeOver;
      result.announcement = result.status;
      break;
    case Phase::kPerson:
      result.glow_visible = false;
      result.cursor_allowed = false;
      result.status = u"You are in control";
      if (result.detail.empty()) {
        result.detail = view.click_was_in_flight
                            ? u"A click was already under way and finished"
                            : u"The agent is paused";
      } else if (view.click_was_in_flight) {
        result.detail += u" \u00b7 a click was already under way and finished";
      }
      result.primary = PrimaryAction::kHandBack;
      result.primary_enabled = true;
      result.announcement =
          view.click_was_in_flight
              ? u"You are in control. A click was already under way and "
                u"finished first."
              : u"You are in control. The agent is paused.";
      break;
    case Phase::kHandedBack:
      result.status = u"Agent is in control";
      if (result.detail.empty()) {
        result.detail = u"It will look at the page again before it acts";
      } else {
        result.detail += u" \u00b7 it will look at the page again first";
      }
      result.primary = PrimaryAction::kTakeOver;
      result.primary_enabled = true;
      result.announcement =
          u"The agent has control again and will look at the page first";
      break;
  }
  if (view.phase != Phase::kPerson && !view.account_note.empty()) {
    result.detail = result.detail.empty()
                        ? view.account_note
                        : result.detail + u" \u00b7 " + view.account_note;
  }
  // Why the person has the Space, when the local agent connection says.
  if (view.phase == Phase::kPerson && !view.person_note.empty()) {
    result.detail = view.person_note;
  }
  if (!request_error.empty()) {
    result.detail = request_error;
  }
  return result;
}

base::TimeDelta GlideDuration(double distance_dip, bool reduced_motion) {
  if (reduced_motion || !std::isfinite(distance_dip) || distance_dip <= 0) {
    return base::TimeDelta();
  }
  const int ms = static_cast<int>(std::lround(distance_dip / kGlideSpeedDipPerMs));
  return base::Milliseconds(std::clamp(ms, kMinGlideMs, kMaxGlideMs));
}

}  // namespace cloud_chrome::agent_control
