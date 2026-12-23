// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_REMOTE_CLOUD_CHROME_LOGIN_HANDLER_H_
#define CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_REMOTE_CLOUD_CHROME_LOGIN_HANDLER_H_

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/files/scoped_file.h"
#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/automation/native_page_runtime.h"
#include "chrome/browser/ui/webui/cloud_chrome_remote/cloud_chrome_remote.mojom.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "url/gurl.h"

namespace content {
class WebUI;
}

namespace cloud_chrome::launcher {
struct SandboxStatus;
}  // namespace cloud_chrome::launcher

namespace cloud_chrome::remote {

class CloudChromeLoginHandler : public mojom::PageHandler {
 public:
  CloudChromeLoginHandler(content::WebUI* web_ui,
                          mojo::PendingReceiver<mojom::PageHandler> receiver);
  CloudChromeLoginHandler(const CloudChromeLoginHandler&) = delete;
  CloudChromeLoginHandler& operator=(const CloudChromeLoginHandler&) = delete;
  ~CloudChromeLoginHandler() override;

  void ViewerRequest(uint32_t request_id,
                     mojom::ViewerOperation operation,
                     const std::string& transfer_id,
                     const std::string& body,
                     ViewerRequestCallback callback) override;
  void CancelViewerRequest(uint32_t request_id) override;
  void SignIn(SignInCallback callback) override;
  void CancelSignIn() override;
  void GetAccount(GetAccountCallback callback) override;
  void LastSignInMessage(LastSignInMessageCallback callback) override;
  void SignOut(SignOutCallback callback) override;
  void CreateAndPairNativeSpace(
      CreateAndPairNativeSpaceCallback callback) override;
  void ListNativeSpaces(ListNativeSpacesCallback callback) override;
  void PairNativeSpace(const std::string& product_space_id,
                       PairNativeSpaceCallback callback) override;
  void ListLocalMoveSources(
      ListLocalMoveSourcesCallback callback) override;
  void BeginLocalMove(const std::string& source_handle,
                      const std::string& destination_space_id,
                      BeginLocalMoveCallback callback) override;
  void RunLocalMove(const std::string& transfer_id,
                    const std::string& action,
                    RunLocalMoveCallback callback) override;

 private:
  void OnAccountLoaded();
  void OnAccountSignIn(bool success, const std::string& message);
  void OnLogout(bool revoked);
  void OnListSpaces(std::optional<std::string> response_body);
  enum class JsonRequestKind { kSession, kSidebarList, kCommandPoll };
  void CancelJsonRequests();
  std::unique_ptr<network::SimpleURLLoader>& LoaderFor(JsonRequestKind kind);
  void RequestJson(
      std::string method,
      std::string path,
      base::DictValue body,
      int expected_status,
      base::OnceCallback<void(std::optional<std::string>)> callback,
      int alternate_status = 0,
      JsonRequestKind kind = JsonRequestKind::kSession);
  void OnPairSpaceList(std::string product_space_id,
                       std::optional<std::string> response_body);
  void OnCreateNativeSpace(std::optional<std::string> response_body);
  void ReattachNativeSpace(bool force_rebind = false);
  void OnReattachSpaceList(std::string local_space_id,
                           std::string product_space_id,
                           std::string profile_ref,
                           uint64_t previous_runtime_generation,
                           std::optional<std::string> response_body);
  void OnReattachBindResponse(std::string local_space_id,
                              std::string product_space_id,
                              std::string profile_ref,
                              uint64_t runtime_generation,
                              std::optional<std::string> response_body);
  void OnPairBindResponse(std::string product_space_id,
                          std::string local_space_id,
                          uint64_t runtime_generation,
                          std::optional<std::string> response_body);
  void PollNativeControl();
  // Starts following the paired Space's agent control view and shows it in the
  // window that holds this page. Idempotent.
  void StartAgentControl(const std::string& product_space_id);
  void StopAgentControl();
  void OnNativeControlPoll(std::optional<std::string> response_body);
  void OnNativeControlAck(std::optional<std::string> response_body);
  void PollNativeCommand();
  void OnNativeCommandPoll(std::optional<std::string> response_body);
  void OnNativeCommandExecuted(
      std::string request_id,
      cloud_chrome::automation::NativePageRuntime::Result result);
  void SendNativeCommandResult(std::string request_id,
                               base::DictValue result_body);
  void OnNativeCommandResult(std::string request_id,
                             std::optional<std::string> response_body);
  bool ExecuteNativeTransferCommand(std::string request_id,
                                    std::string principal_id,
                                    const base::DictValue& command);
  void RememberConfirmedLocalMoveClose(std::string transfer_id,
                                       std::string source_handle);
  void RequestNativeTransfer(
      const std::string& transfer_id,
      const std::string& action,
      base::OnceCallback<void(int, std::string)> callback);
  void OnNativeTransferResponse(
      uint32_t request_id,
      std::optional<std::string> response_body);
  void CancelNativeTransferRequests();
  bool ValidateCurrentHumanLease(std::string_view expected_space_id,
                                 uint64_t expected_epoch) const;
  void EnsureNativePageRuntime();
  void ResolvePairing(std::string status,
                      bool success,
                      bool control_ready = false);
  void RejectLogin(const std::string& reason);
  // The product origin: the launcher's worker in launcher mode, else the
  // --cloud-chrome-product-origin switch when it matches the pinned worker.
  std::optional<GURL> CurrentProductOrigin() const;
  // The worker's native bridge credential from the launcher or the token file.
  std::optional<std::string> CurrentBridgeToken() const;
  void OnLauncherSandbox(const cloud_chrome::launcher::SandboxStatus& status);

  struct PendingViewerRequest {
    std::unique_ptr<network::SimpleURLLoader> loader;
    ViewerRequestCallback callback;
    // The Space a successful kOpenViewer request opens (shown with the agent
    // control view in this window); empty for other requests.
    std::string open_space_id;
  };
  struct NativeMoveSourceState {
    std::string handle;
    std::string page_id;
    std::string title;
    std::string url;
    std::string document_identity;
    uint64_t tab_generation = 0;
    uint64_t epoch = 0;
    uint64_t runtime_generation = 0;
    std::string product_space_id;
    std::string local_space_id;
    std::string profile_ref;
    std::string channel_token;
    std::string native_instance_id;
  };
  struct LocalMoveState {
    std::string source_handle;
    std::string destination_space_id;
    bool terminal = false;
  };
  struct PendingNativeTransferRequest {
    std::unique_ptr<network::SimpleURLLoader> loader;
    base::OnceCallback<void(int, std::string)> callback;
  };
  void OnViewerResponse(uint32_t request_id, std::optional<std::string> body);
  std::map<uint32_t, PendingViewerRequest> viewer_requests_;
  std::map<uint32_t, PendingNativeTransferRequest>
      native_transfer_requests_;
  std::map<std::string, NativeMoveSourceState, std::less<>>
      native_move_sources_;
  std::vector<std::string> native_move_source_order_;
  std::map<std::string, LocalMoveState, std::less<>> local_moves_;
  std::vector<std::string> local_move_order_;
  std::map<std::string, base::DictValue, std::less<>>
      completed_local_move_closes_;
  std::vector<std::string> completed_local_move_close_order_;
  uint32_t next_native_transfer_request_id_ = 0;
  raw_ptr<content::WebUI> web_ui_;
  mojo::Receiver<mojom::PageHandler> receiver_;
  SignInCallback sign_in_callback_;
  SignOutCallback sign_out_callback_;
  PairNativeSpaceCallback pairing_callback_;
  ListNativeSpacesCallback list_spaces_callback_;
  std::string pairing_product_space_id_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  std::unique_ptr<network::SimpleURLLoader> sidebar_list_loader_;
  std::unique_ptr<network::SimpleURLLoader> command_poll_loader_;
  // True while CloudAccountService runs a sign-in this page asked for.
  bool account_sign_in_pending_ = false;
  std::string product_origin_;
  std::string session_id_;
  // Launcher mode (decision D6): no launch switches; the install's sandbox
  // from CloudLauncherClient supplies the origin, bearer and bridge token.
  bool launcher_mode_ = false;
  GURL launcher_worker_origin_;
  std::string launcher_bridge_token_;
  std::string last_sign_in_message_;
  std::string last_system_id_;
  bool message_names_sender_ = false;
  std::string subject_id_;
  std::string native_bridge_token_;
  uint64_t loader_generation_ = 0;
  std::string paired_local_space_id_;
  std::string paired_product_space_id_;
  std::string paired_channel_token_;
  std::string paired_profile_ref_;
  uint64_t paired_runtime_generation_ = 0;
  std::string native_command_consumer_id_;
  std::unique_ptr<cloud_chrome::automation::NativePageRuntime>
      native_page_runtime_;
  std::map<std::string, base::DictValue, std::less<>>
      completed_native_commands_;
  std::vector<std::string> completed_native_command_order_;
  std::string active_native_request_id_;
  base::RepeatingTimer native_control_poll_timer_;
  // The Space this page started the agent control view for (glow, cursor and
  // control bar of the window), and the subscription that makes a takeover or
  // a hand back reach the native lease at once instead of at the next poll.
  std::string agent_control_space_id_;
  base::CallbackListSubscription agent_control_phase_subscription_;
  bool native_control_poll_in_flight_ = false;
  bool native_command_poll_in_flight_ = false;
  bool native_command_execution_in_flight_ = false;
  base::WeakPtrFactory<CloudChromeLoginHandler> weak_factory_{this};
};

}  // namespace cloud_chrome::remote

#endif  // CHROME_BROWSER_UI_WEBUI_CLOUD_CHROME_REMOTE_CLOUD_CHROME_LOGIN_HANDLER_H_
