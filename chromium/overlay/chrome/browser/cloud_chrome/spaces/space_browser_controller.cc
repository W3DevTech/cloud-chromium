// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/spaces/space_browser_controller.h"

#include <utility>

#include "base/functional/bind.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/tab_list/tab_list_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/profiles/profile.h"
#include "ui/base/base_window.h"

namespace cloud_chrome::spaces {

SpaceBrowserController::SpaceBrowserController(SpaceRegistry* registry)
    : registry_(registry ? registry->GetWeakPtr() : nullptr) {}

SpaceBrowserController::~SpaceBrowserController() {
  weak_ptr_factory_.InvalidateWeakPtrs();
  DrainPendingCallbacks();
}

void SpaceBrowserController::CreateWindowForSpace(
    std::string space_id,
    Profile* profile,
    BrowserWindowCallback callback) {
  if (!registry_ || !SpaceRegistry::IsValidSpaceId(space_id) || !profile) {
    if (callback) {
      std::move(callback).Run(nullptr);
    }
    return;
  }

  if (registry_->BindProfile(space_id, profile) !=
          SpaceRegistry::BindResult::kBound ||
      registry_->GetBrowserWindow(space_id) ||
      pending_creations_.contains(space_id)) {
    if (callback) {
      std::move(callback).Run(nullptr);
    }
    return;
  }

  pending_creations_.emplace(space_id, std::move(callback));

  BrowserWindowCreateParams create_params(*profile,
                                           /*from_user_gesture=*/false);
  // A Space window is opened for an explicitly selected profile. It must not
  // trigger global session restore or race the initial Space navigation with
  // startup/session-restore URLs.
  create_params.should_trigger_session_restore = false;
  CreateBrowserWindow(
      std::move(create_params),
      base::BindOnce(&SpaceBrowserController::OnWindowCreated,
                     weak_ptr_factory_.GetWeakPtr(), std::move(space_id)));
}

// static
void SpaceBrowserController::OnWindowCreated(
    base::WeakPtr<SpaceBrowserController> controller,
    std::string space_id,
    BrowserWindowInterface* browser_window) {
  if (!controller) {
    if (browser_window && browser_window->GetWindow()) {
      browser_window->GetWindow()->Close();
    }
    return;
  }
  controller->HandleWindowCreated(std::move(space_id), browser_window);
}

void SpaceBrowserController::HandleWindowCreated(
    std::string space_id,
    BrowserWindowInterface* browser_window) {
  auto pending = pending_creations_.find(space_id);
  if (pending == pending_creations_.end()) {
    CloseRejectedWindow(browser_window);
    return;
  }
  BrowserWindowCallback callback = std::move(pending->second);
  pending_creations_.erase(pending);

  if (!registry_ ||
      (browser_window &&
       registry_->BindBrowserWindow(space_id, browser_window) !=
           SpaceRegistry::BindResult::kBound)) {
    CloseRejectedWindow(browser_window);
    browser_window = nullptr;
  }

  // Space windows skip global session restoration; ensure the accepted window
  // still opens with one normal tab. Do not duplicate a tab Chromium created.
  if (browser_window) {
    TabListInterface* tab_list = TabListInterface::From(browser_window);
    if (!tab_list) {
      CloseRejectedWindow(browser_window);
      browser_window = nullptr;
    } else if (tab_list->GetTabCount() == 0) {
      tab_list->OpenTab(GURL(), /*index=*/-1, /*foreground=*/true);
    }
  }

  if (callback) {
    std::move(callback).Run(browser_window);
  }
}

void SpaceBrowserController::DrainPendingCallbacks() {
  auto pending = std::move(pending_creations_);
  pending_creations_.clear();
  for (auto& entry : pending) {
    if (entry.second) {
      std::move(entry.second).Run(nullptr);
    }
  }
}

void SpaceBrowserController::CloseRejectedWindow(
    BrowserWindowInterface* browser_window) {
  if (browser_window && browser_window->GetWindow()) {
    browser_window->GetWindow()->Close();
  }
}

}  // namespace cloud_chrome::spaces
