// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_dialogs.h"

#include <utility>

#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/web_contents.h"

namespace cloud_chrome::local_agent {

namespace {

base::TimeDelta g_answer_time = AgentDialogs::kAnswerTime;

}  // namespace

AgentDialogs::Dialog::Dialog() = default;
AgentDialogs::Dialog::Dialog(const Dialog&) = default;
AgentDialogs::Dialog::~Dialog() = default;

// static
void AgentDialogs::SetAnswerTimeForTesting(base::TimeDelta time) {
  g_answer_time = time;
}

AgentDialogs::AgentDialogs(content::WebContents* web_contents)
    : content::WebContentsObserver(web_contents),
      content::WebContentsUserData<AgentDialogs>(*web_contents) {}

AgentDialogs::~AgentDialogs() = default;

void AgentDialogs::Answer(bool accept, const std::u16string* text) {
  if (!callback_) {
    return;
  }
  timer_.Stop();
  const std::u16string input =
      text ? *text : accept ? dialog_.default_prompt : std::u16string();
  // Taken out first: the page goes on at once and may ask again.
  std::move(callback_).Run(accept, input);
}

void AgentDialogs::Cancel() {
  Answer(false, nullptr);
}

void AgentDialogs::RunJavaScriptDialog(
    content::WebContents* web_contents,
    content::RenderFrameHost* render_frame_host,
    content::JavaScriptDialogType dialog_type,
    const std::u16string& message_text,
    const std::u16string& default_prompt_text,
    DialogClosedCallback callback,
    bool* did_suppress_message) {
  Cancel();
  *did_suppress_message = false;
  dialog_ = Dialog();
  dialog_.id = "dialog-" + base::NumberToString(base::RandUint64());
  dialog_.kind =
      dialog_type == content::JAVASCRIPT_DIALOG_TYPE_ALERT     ? "alert"
      : dialog_type == content::JAVASCRIPT_DIALOG_TYPE_CONFIRM ? "confirm"
                                                              : "prompt";
  dialog_.message = message_text;
  dialog_.default_prompt = default_prompt_text;
  dialog_.process_id =
      render_frame_host->GetProcess()->GetID().GetUnsafeValue();
  dialog_.site =
      SecretHideList::SiteOf(render_frame_host->GetLastCommittedOrigin());
  callback_ = std::move(callback);
  timer_.Start(FROM_HERE, g_answer_time,
               base::BindOnce(&AgentDialogs::OnTimeUp, base::Unretained(this)));
  if (LocalAgentService* service = LocalAgentService::Get()) {
    service->OnDialogOpened(web_contents);
  }
}

void AgentDialogs::RunBeforeUnloadDialog(
    content::WebContents* web_contents,
    content::RenderFrameHost* render_frame_host,
    bool is_reload,
    DialogClosedCallback callback) {
  std::move(callback).Run(true, std::u16string());
}

bool AgentDialogs::HandleJavaScriptDialog(
    content::WebContents* web_contents,
    bool accept,
    const std::u16string* prompt_override) {
  if (!callback_) {
    return false;
  }
  Answer(accept, prompt_override);
  return true;
}

void AgentDialogs::CancelDialogs(content::WebContents* web_contents,
                                 bool reset_state) {
  Cancel();
}

void AgentDialogs::DidStartNavigation(content::NavigationHandle* navigation) {
  // As the browser's own box: a load that leaves the page closes it.
  if (navigation->IsInPrimaryMainFrame() && !navigation->IsSameDocument()) {
    Cancel();
  }
}

void AgentDialogs::PrimaryMainFrameRenderProcessGone(
    base::TerminationStatus status) {
  Cancel();
}

void AgentDialogs::WebContentsDestroyed() {
  Cancel();
}

void AgentDialogs::OnTimeUp() {
  Cancel();
  if (LocalAgentService* service = LocalAgentService::Get()) {
    service->OnDialogTimedOut(web_contents());
  }
}

WEB_CONTENTS_USER_DATA_KEY_IMPL(AgentDialogs);

}  // namespace cloud_chrome::local_agent
