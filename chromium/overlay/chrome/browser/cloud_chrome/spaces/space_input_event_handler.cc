// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_input_event_handler.h"

#include <memory>

#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_input_gate.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "ui/aura/window.h"
#include "ui/base/base_window.h"
#include "ui/events/event.h"

namespace cloud_chrome::spaces {

namespace {

bool IsDescendantOf(aura::Window* target, aura::Window* ancestor) {
  for (aura::Window* current = target; current; current = current->parent()) {
    if (current == ancestor) {
      return true;
    }
  }
  return false;
}

bool IsPageTarget(aura::Window* target, aura::Window* browser_native_window,
                  TabListInterface* tab_list) {
  if (!target || !browser_native_window || !tab_list ||
      !IsDescendantOf(target, browser_native_window)) {
    return false;
  }

  for (tabs::TabInterface* tab : tab_list->GetAllTabs()) {
    if (!tab || !tab->GetContents()) {
      continue;
    }
    auto* contents_window =
        static_cast<aura::Window*>(tab->GetContents()->GetNativeView());
    if (contents_window && IsDescendantOf(target, contents_window)) {
      return true;
    }
  }
  return false;
}

}  // namespace

SpaceInputEventTargetResolver::SpaceInputEventTargetResolver(
    BrowserWindowInterface* browser_window)
    : browser_window_(browser_window) {
  if (browser_window_ && browser_window_->GetWindow()) {
    native_window_ = static_cast<aura::Window*>(
        browser_window_->GetWindow()->GetNativeWindow());
  }
}

SpaceInputEventTargetResolver::~SpaceInputEventTargetResolver() = default;

void SpaceInputEventTargetResolver::Reset() {
  browser_window_ = nullptr;
  native_window_ = nullptr;
}

SpaceInputEventTargetResolver::TargetKind
SpaceInputEventTargetResolver::Resolve(aura::Window* target) const {
  if (!target || !native_window_ ||
      !IsDescendantOf(target, native_window_)) {
    return TargetKind::kOutsideBrowserWindow;
  }

  TabListInterface* tab_list = TabListInterface::From(browser_window_);
  return IsPageTarget(target, native_window_, tab_list)
             ? TargetKind::kPageContent
             : TargetKind::kBrowserChrome;
}

SpaceInputEventHandler::SpaceInputEventHandler(
    BrowserWindowInterface* browser_window,
    const SpaceRegistry* registry,
    const SpaceControlLeaseRegistry* leases)
    : browser_window_(browser_window),
      target_resolver_(browser_window),
      owned_input_gate_(std::make_unique<SpaceInputGate>(registry, leases)) {
  if (!browser_window_ || !browser_window_->GetWindow()) {
    return;
  }

  native_window_ = static_cast<aura::Window*>(
      browser_window_->GetWindow()->GetNativeWindow());
  if (!native_window_) {
    return;
  }

  native_window_->AddPreTargetHandler(this);
  browser_close_subscription_ = std::make_unique<base::CallbackListSubscription>(
      browser_window_->RegisterBrowserDidClose(base::BindRepeating(
          &SpaceInputEventHandler::OnBrowserDidClose,
          base::Unretained(this))));
}

SpaceInputEventHandler::~SpaceInputEventHandler() {
  browser_close_subscription_.reset();
  if (native_window_) {
    native_window_->RemovePreTargetHandler(this);
  }
}

void SpaceInputEventHandler::OnBrowserDidClose(
    BrowserWindowInterface* browser_window) {
  if (browser_window != browser_window_) {
    return;
  }
  browser_close_subscription_.reset();
  if (native_window_) {
    native_window_->RemovePreTargetHandler(this);
    native_window_ = nullptr;
  }
  target_resolver_.Reset();
  browser_window_ = nullptr;
}

bool SpaceInputEventHandler::IsPageInputEvent(const ui::Event& event) const {
  // EF_IS_SYNTHESIZED is only a source hint, never an authorization signal.
  // Fail closed for all page input while an agent owns the Space. A future
  // authenticated agent event source must use an explicit authorization path;
  // it must not bypass this filter merely by setting the synthesized bit.
  return event.IsKeyEvent() || event.IsMouseEvent() || event.IsScrollEvent() ||
         event.IsTouchEvent() || event.IsGestureEvent();
}

void SpaceInputEventHandler::OnEvent(ui::Event* event) {
  if (!event || !owned_input_gate_ || !browser_window_ ||
      !IsPageInputEvent(*event) || !event->target()) {
    return;
  }

  auto* target = static_cast<aura::Window*>(event->target());
  if (target_resolver_.Resolve(target) !=
      SpaceInputEventTargetResolver::TargetKind::kPageContent) {
    return;
  }

  if (owned_input_gate_->CheckHumanInput(browser_window_) !=
          SpaceInputGate::Decision::kAgentOwnsSpace ||
      !event->cancelable()) {
    return;
  }

  event->SetHandled();
}

}  // namespace cloud_chrome::spaces
