// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_HOST_INTERFACE_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_HOST_INTERFACE_H_

namespace cloud_chrome::command_bar {

// The views object that presents the bar. The service lives in a non-views
// target and talks to the host only through this interface. A host must
// present a fresh page for every Show(); it must not reuse a cached page.
class CommandBarHostInterface {
 public:
  virtual ~CommandBarHostInterface() = default;

  // Presents a fresh bar. Returns false when nothing was presented (no window,
  // or the previous bar has not finished closing). The service then treats the
  // show as never having started, so the caller keeps stock new-tab behavior
  // instead of swallowing the command with no visible bar.
  virtual bool Show() = 0;
  // Closes the bar if it is showing. Safe to call when not showing.
  virtual void Hide() = 0;
  // Moves focus to an already-showing bar (key-repeat path).
  virtual void Focus() = 0;
  virtual bool IsShowing() const = 0;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_HOST_INTERFACE_H_
