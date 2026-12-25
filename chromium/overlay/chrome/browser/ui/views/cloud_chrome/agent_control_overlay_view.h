// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_CONTROL_OVERLAY_VIEW_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_CONTROL_OVERLAY_VIEW_H_

#include <memory>
#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_session.h"
#include "chrome/browser/cloud_chrome/agent_control/control_presentation.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/gfx/animation/animation_delegate.h"
#include "ui/gfx/animation/throb_animation.h"
#include "ui/gfx/geometry/point_f.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/label.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/view.h"
#include "ui/views/view_targeter_delegate.h"

namespace views {
class MdTextButton;
}  // namespace views

namespace cloud_chrome::views {

// The blue glow around the whole window while an agent is in control. It only
// paints: it never takes an event.
class AgentGlowView : public ::views::View, public gfx::AnimationDelegate {
  METADATA_HEADER(AgentGlowView, ::views::View)

 public:
  AgentGlowView();
  AgentGlowView(const AgentGlowView&) = delete;
  AgentGlowView& operator=(const AgentGlowView&) = delete;
  ~AgentGlowView() override;

  // Shows or hides the glow. A glow that pulses stays steady when `pulse` is
  // false (reduced motion, or a window nobody can see).
  void SetGlowActive(bool active, bool pulse);
  bool glow_active() const { return active_; }
  bool pulsing() const { return throb_.is_animating(); }

  // views::View:
  void OnPaint(gfx::Canvas* canvas) override;

  // gfx::AnimationDelegate:
  void AnimationProgressed(const gfx::Animation* animation) override;

 private:
  gfx::ThrobAnimation throb_{this};
  float pulse_ = 1.0f;
  bool active_ = false;
};

// The agent's mouse pointer. The person's own pointer is never touched; this is
// a picture that moves.
class AgentCursorView : public ::views::View {
  METADATA_HEADER(AgentCursorView, ::views::View)

 public:
  // The picture is drawn this far inside the view so that its shadow is not
  // cut off; the pointer's tip is at this offset.
  static constexpr int kTipOffset = 6;
  static constexpr int kSize = 30;

  AgentCursorView();
  AgentCursorView(const AgentCursorView&) = delete;
  AgentCursorView& operator=(const AgentCursorView&) = delete;
  ~AgentCursorView() override;

  void OnPaint(gfx::Canvas* canvas) override;
};

// The ring that shows where the agent clicked.
class AgentClickRingView : public ::views::View {
  METADATA_HEADER(AgentClickRingView, ::views::View)

 public:
  static constexpr int kSize = 36;

  AgentClickRingView();
  AgentClickRingView(const AgentClickRingView&) = delete;
  AgentClickRingView& operator=(const AgentClickRingView&) = delete;
  ~AgentClickRingView() override;

  void OnPaint(gfx::Canvas* canvas) override;
};

// The label next to the cursor ("Clicking Continue"). The text comes from a web
// page (a button's name): it is drawn as plain text only.
class AgentCursorChipView : public ::views::BoxLayoutView {
  METADATA_HEADER(AgentCursorChipView, ::views::BoxLayoutView)

 public:
  static constexpr int kMaxWidth = 220;

  AgentCursorChipView();
  AgentCursorChipView(const AgentCursorChipView&) = delete;
  AgentCursorChipView& operator=(const AgentCursorChipView&) = delete;
  ~AgentCursorChipView() override;

  void SetText(const std::u16string& text);
  std::u16string_view text() const;

 private:
  raw_ptr<::views::Label> label_ = nullptr;
};

// The control bar: who is in control, the task, Take over or Hand back, Stop.
class AgentControlBarView : public ::views::BoxLayoutView {
  METADATA_HEADER(AgentControlBarView, ::views::BoxLayoutView)

 public:
  struct Callbacks {
    Callbacks();
    Callbacks(const Callbacks&);
    Callbacks& operator=(const Callbacks&);
    ~Callbacks();

    base::RepeatingClosure take_over;
    base::RepeatingClosure hand_back;
    base::RepeatingClosure stop;
  };

  static constexpr int kMaxWidth = 640;

  explicit AgentControlBarView(Callbacks callbacks);
  AgentControlBarView(const AgentControlBarView&) = delete;
  AgentControlBarView& operator=(const AgentControlBarView&) = delete;
  ~AgentControlBarView() override;

  void SetPresentation(const agent_control::Presentation& presentation);

  ::views::Label* status_label() { return status_label_; }
  ::views::Label* detail_label() { return detail_label_; }
  ::views::Label* profile_label() { return profile_label_; }
  ::views::MdTextButton* primary_button() { return primary_button_; }
  ::views::MdTextButton* stop_button() { return stop_button_; }

 private:
  void OnPrimaryPressed();

  Callbacks callbacks_;
  agent_control::PrimaryAction primary_action_ =
      agent_control::PrimaryAction::kNone;
  raw_ptr<::views::View> dot_ = nullptr;
  raw_ptr<::views::Label> status_label_ = nullptr;
  raw_ptr<::views::Label> detail_label_ = nullptr;
  raw_ptr<::views::Label> profile_label_ = nullptr;
  raw_ptr<::views::MdTextButton> primary_button_ = nullptr;
  raw_ptr<::views::MdTextButton> stop_button_ = nullptr;
  std::u16string last_announcement_;
};

// Everything the person sees while an agent works in a window: the glow, the
// agent cursor with its label and click ring, and the control bar. It is a
// native view above the page, so a web page cannot see, fake, cover or reach it,
// and a screenshot of the page (made from the page's own surface) never holds
// it. It takes no mouse event except on the bar; a click on the page is the
// page's (or, while an agent is in control, nobody's).
class AgentControlOverlayView
    : public ::views::View,
      public ::views::ViewTargeterDelegate,
      public agent_control::AgentControlSession::Observer {
  METADATA_HEADER(AgentControlOverlayView, ::views::View)

 public:
  // The page area in this view's coordinates; empty when there is no page.
  using ContentsRectProvider = base::RepeatingCallback<gfx::Rect()>;
  // Whether the window shows its glow animation and glides the cursor now
  // (visible and not covered); a window nobody sees skips every animation.
  using WatchingProvider = base::RepeatingCallback<bool()>;

  AgentControlOverlayView(agent_control::AgentControlSession* session,
                          ContentsRectProvider contents_rect,
                          WatchingProvider watching);
  AgentControlOverlayView(const AgentControlOverlayView&) = delete;
  AgentControlOverlayView& operator=(const AgentControlOverlayView&) = delete;
  ~AgentControlOverlayView() override;

  AgentGlowView* glow() { return glow_; }
  AgentCursorView* cursor() { return cursor_; }
  AgentCursorChipView* chip() { return chip_; }
  AgentClickRingView* ring() { return ring_; }
  AgentControlBarView* bar() { return bar_; }

  // Where the cursor's tip is (or is gliding to), in this view's coordinates.
  std::optional<gfx::PointF> cursor_target_for_testing() const {
    return cursor_target_;
  }
  bool cursor_gliding_for_testing() const { return arrival_timer_.IsRunning(); }

  // Applies the session's current presentation again (the window's visibility
  // or the reduced-motion setting changed).
  void Refresh();

  // views::View:
  void Layout(PassKey) override;
  // views::ViewTargeterDelegate:
  bool DoesIntersectRect(const ::views::View* target,
                         const gfx::Rect& rect) const override;

  // AgentControlSession::Observer:
  void OnPresentationChanged(
      const agent_control::Presentation& presentation) override;
  void OnCursorTarget(const agent_control::CursorTarget& target) override;

 private:
  void ApplyPresentation(const agent_control::Presentation& presentation);
  void MoveCursorTo(const agent_control::CursorTarget& target,
                    gfx::PointF destination,
                    base::TimeDelta duration);
  void PlaceChip(gfx::PointF tip, base::TimeDelta duration);
  void OnCursorArrived(std::string action_id, bool show_click);
  void HideCursor();
  void ShowClickRing(gfx::PointF at);
  gfx::PointF MapToWindow(const agent_control::ActionPosition& position,
                          const gfx::Rect& contents) const;

  raw_ptr<agent_control::AgentControlSession> session_;
  ContentsRectProvider contents_rect_;
  WatchingProvider watching_;
  raw_ptr<AgentGlowView> glow_ = nullptr;
  raw_ptr<AgentClickRingView> ring_ = nullptr;
  raw_ptr<AgentCursorView> cursor_ = nullptr;
  raw_ptr<AgentCursorChipView> chip_ = nullptr;
  raw_ptr<AgentControlBarView> bar_ = nullptr;
  std::optional<gfx::PointF> cursor_target_;
  bool cursor_shown_ = false;
  bool cursor_allowed_ = false;
  std::string arriving_action_id_;
  base::OneShotTimer arrival_timer_;
  base::OneShotTimer ring_timer_;
  base::WeakPtrFactory<AgentControlOverlayView> weak_factory_{this};
};

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_AGENT_CONTROL_OVERLAY_VIEW_H_
