// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_ONBOARDING_HOST_H_
#define CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_ONBOARDING_HOST_H_

class BrowserWindowInterface;

namespace content {
class WebContents;
}  // namespace content

namespace cloud_chrome::onboarding {

// The window that shows the onboarding page on its own, as the code behind the
// page sees it. At most one exists. The window itself is in
// //chrome/browser/ui/views/cloud_chrome.
class OnboardingHost {
 public:
  // Null while there is no onboarding window.
  static OnboardingHost* Get();

  OnboardingHost(const OnboardingHost&) = delete;
  OnboardingHost& operator=(const OnboardingHost&) = delete;

  virtual content::WebContents* contents() = 0;
  // The browser window the onboarding was asked for from; null on a first run.
  virtual BrowserWindowInterface* opener_window() = 0;
  // Whether it stands in front of the first browser window, rather than having
  // been opened from a running browser.
  virtual bool first_run() const = 0;
  // Whether the last session is still to be restored, once the window closes.
  virtual bool session_deferred() const = 0;
  virtual void Activate() = 0;
  // Closes the window soon; the browser opens then.
  virtual void Finish() = 0;

 protected:
  OnboardingHost() = default;
  virtual ~OnboardingHost();

  static void Set(OnboardingHost* host);
};

}  // namespace cloud_chrome::onboarding

#endif  // CHROME_BROWSER_CLOUD_CHROME_ONBOARDING_ONBOARDING_HOST_H_
