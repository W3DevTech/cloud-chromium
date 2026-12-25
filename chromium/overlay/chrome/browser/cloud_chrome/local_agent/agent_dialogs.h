// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_DIALOGS_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_DIALOGS_H_

#include <string>

#include "base/time/time.h"
#include "base/timer/timer.h"
#include "content/public/browser/javascript_dialog_manager.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"

namespace cloud_chrome::local_agent {

// An `alert`, `confirm` or `prompt` of a tab an agent holds. Nothing is shown:
// the page waits until the agent answers, the time is up, or the agent's hold
// ends. One at a time, as a page asks one at a time. "Leave this page?" is
// never asked.
class AgentDialogs final : public content::JavaScriptDialogManager,
                           public content::WebContentsObserver,
                           public content::WebContentsUserData<AgentDialogs> {
 public:
  // How long the page waits for an answer.
  static constexpr base::TimeDelta kAnswerTime = base::Seconds(60);
  static void SetAnswerTimeForTesting(base::TimeDelta time);

  struct Dialog {
    Dialog();
    Dialog(const Dialog&);
    ~Dialog();

    std::string id;
    // "alert", "confirm" or "prompt".
    std::string kind;
    // Of the page: untrusted, and it may repeat a secret.
    std::u16string message;
    std::u16string default_prompt;
    // The renderer that waits: every page in it is held up.
    int process_id = 0;
    // Of the frame that asked, as SecretHideList names sites. What it says may
    // repeat a password of its own site, also where the tab shows another.
    std::string site;
  };

  ~AgentDialogs() override;

  // The one the page waits for, or null.
  const Dialog* pending() const { return callback_ ? &dialog_ : nullptr; }
  // Answers it. `text`: what a prompt gets, its default when null.
  void Answer(bool accept, const std::u16string* text);
  // Answers it "no", as if the person had closed it.
  void Cancel();

  // content::JavaScriptDialogManager:
  void RunJavaScriptDialog(content::WebContents* web_contents,
                           content::RenderFrameHost* render_frame_host,
                           content::JavaScriptDialogType dialog_type,
                           const std::u16string& message_text,
                           const std::u16string& default_prompt_text,
                           DialogClosedCallback callback,
                           bool* did_suppress_message) override;
  void RunBeforeUnloadDialog(content::WebContents* web_contents,
                             content::RenderFrameHost* render_frame_host,
                             bool is_reload,
                             DialogClosedCallback callback) override;
  bool HandleJavaScriptDialog(content::WebContents* web_contents,
                              bool accept,
                              const std::u16string* prompt_override) override;
  void CancelDialogs(content::WebContents* web_contents,
                     bool reset_state) override;

 private:
  friend class content::WebContentsUserData<AgentDialogs>;
  explicit AgentDialogs(content::WebContents* web_contents);

  // content::WebContentsObserver:
  void DidStartNavigation(content::NavigationHandle* navigation) override;
  void PrimaryMainFrameRenderProcessGone(
      base::TerminationStatus status) override;
  void WebContentsDestroyed() override;

  void OnTimeUp();

  Dialog dialog_;
  DialogClosedCallback callback_;
  base::OneShotTimer timer_;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_DIALOGS_H_
