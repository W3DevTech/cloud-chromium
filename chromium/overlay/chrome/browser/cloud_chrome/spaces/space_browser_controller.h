// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_BROWSER_CONTROLLER_H_
#define CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_BROWSER_CONTROLLER_H_

#include <map>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"

class BrowserWindowInterface;
class Profile;

namespace cloud_chrome::spaces {

class SpaceRegistry;

// Creates a normal Chromium window for an already-resolved Space profile and
// registers the resulting window with the Space registry.
class SpaceBrowserController {
 public:
  using BrowserWindowCallback =
      base::OnceCallback<void(BrowserWindowInterface*)>;

  explicit SpaceBrowserController(SpaceRegistry* registry);
  SpaceBrowserController(const SpaceBrowserController&) = delete;
  SpaceBrowserController& operator=(const SpaceBrowserController&) = delete;
  ~SpaceBrowserController();

  // The callback receives null when the Space/profile is invalid, a window is
  // already bound, or Chromium rejects window creation.
  void CreateWindowForSpace(std::string space_id,
                            Profile* profile,
                            BrowserWindowCallback callback);

 private:
  static void OnWindowCreated(base::WeakPtr<SpaceBrowserController> controller,
                              std::string space_id,
                              BrowserWindowInterface* browser_window);
  void HandleWindowCreated(std::string space_id,
                           BrowserWindowInterface* browser_window);
  void DrainPendingCallbacks();
  void CloseRejectedWindow(BrowserWindowInterface* browser_window);

  base::WeakPtr<SpaceRegistry> registry_;
  std::map<std::string, BrowserWindowCallback, std::less<>>
      pending_creations_;
  base::WeakPtrFactory<SpaceBrowserController> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::spaces

#endif  // CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_BROWSER_CONTROLLER_H_
