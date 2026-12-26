// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/machine_viewer_socket.h"

#include <utility>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/machines/machine_wire.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "net/base/isolation_info.h"
#include "net/storage_access_api/status.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/constants.h"
#include "services/network/public/cpp/originating_process_id.h"
#include "services/network/public/mojom/ip_address_space.mojom.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "url/origin.h"
#include "url/url_constants.h"

namespace cloud_chrome::machines {
namespace {

constexpr size_t kMaxTextBytes = 8 * 1024;
constexpr size_t kMaxFrameBytes = 16 * 1024 * 1024;
constexpr size_t kMaxTicketLength = 256;
constexpr base::TimeDelta kRetryAfter = base::Seconds(1);

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("cloudchromium_own_machine_viewer",
                                        R"(
        semantics {
          sender: "CloudChromium own computers"
          description:
            "Receives the picture of a tab that runs on a computer the user "
            "owns, over Tailscale."
          trigger: "The user looks at such a tab."
          data: "A short-lived ticket for that one tab."
          destination: OTHER
          destination_other: "The user's own computer."
          internal {
            contacts { email: "chromium-dev@chromium.org" }
          }
          user_data { type: ACCESS_TOKEN }
          last_reviewed: "2026-12-26"
        }
        policy {
          cookies_allowed: NO
          setting: "Remove the computer from the list of your computers."
          policy_exception_justification: "Not controlled by policy."
        })");

}  // namespace

FramePump::FramePump(Show show) : show_(std::move(show)) {}

FramePump::~FramePump() = default;

void FramePump::Push(std::vector<uint8_t> frame) {
  if (showing_) {
    waiting_ = std::move(frame);
    return;
  }
  Send(std::move(frame));
}

void FramePump::Reset() {
  weak_factory_.InvalidateWeakPtrs();
  showing_ = false;
  waiting_.reset();
}

void FramePump::Send(std::vector<uint8_t> frame) {
  showing_ = true;
  show_.Run(std::move(frame), base::BindOnce(&FramePump::OnShown,
                                             weak_factory_.GetWeakPtr()));
}

void FramePump::OnShown() {
  showing_ = false;
  if (waiting_) {
    std::vector<uint8_t> frame = std::move(*waiting_);
    waiting_.reset();
    Send(std::move(frame));
  }
}

MachineViewerSocket::MachineViewerSocket(FrameCallback on_frame,
                                         base::OnceClosure closed)
    : on_frame_(std::move(on_frame)),
      closed_(std::move(closed)),
      watcher_(FROM_HERE, mojo::SimpleWatcher::ArmingPolicy::MANUAL) {}

MachineViewerSocket::~MachineViewerSocket() = default;

void MachineViewerSocket::Connect(network::mojom::NetworkContext* context,
                                  const GURL& url,
                                  const std::string& ticket) {
  auto handshake = handshake_receiver_.BindNewPipeAndPassRemote();
  handshake_receiver_.set_disconnect_handler(
      base::BindOnce(&MachineViewerSocket::Close, base::Unretained(this)));
  context->CreateWebSocket(
      url, {base::StrCat({"cloud-chrome.viewer.", ticket})},
      net::StorageAccessApiStatus::kNone,
      net::IsolationInfo::CreateForInternalRequest(url::Origin::Create(url)),
      /*additional_headers=*/{}, network::OriginatingProcessId::browser(),
      url::Origin::Create(GURL(kViewerOrigin)),
      network::mojom::ClientSecurityState::New(),
      network::mojom::kWebSocketOptionBlockAllCookies,
      net::MutableNetworkTrafficAnnotationTag(kTrafficAnnotation),
      std::move(handshake),
      /*url_loader_network_observer=*/mojo::NullRemote(),
      /*auth_handler=*/mojo::NullRemote(),
      /*header_client=*/mojo::NullRemote(),
      /*throttling_profile_id=*/std::nullopt,
      network::GetNoOpNetworkRestrictionsId(),
      /*target_address_space=*/network::mojom::IPAddressSpace::kUnknown,
      /*target_network=*/std::nullopt);
}

void MachineViewerSocket::OnOpeningHandshakeStarted(
    network::mojom::WebSocketHandshakeRequestPtr request) {}

void MachineViewerSocket::OnFailure(const std::string& message,
                                    int32_t net_error,
                                    int32_t response_code) {
  Close();
}

void MachineViewerSocket::OnConnectionEstablished(
    mojo::PendingRemote<network::mojom::WebSocket> socket,
    mojo::PendingReceiver<network::mojom::WebSocketClient> client_receiver,
    network::mojom::WebSocketHandshakeResponsePtr response,
    mojo::ScopedDataPipeConsumerHandle readable,
    mojo::ScopedDataPipeProducerHandle writable) {
  // The network service is done with the handshake pipe.
  handshake_receiver_.reset();
  socket_.Bind(std::move(socket));
  socket_.set_disconnect_handler(
      base::BindOnce(&MachineViewerSocket::Close, base::Unretained(this)));
  client_receiver_.Bind(std::move(client_receiver));
  client_receiver_.set_disconnect_handler(
      base::BindOnce(&MachineViewerSocket::Close, base::Unretained(this)));
  readable_ = std::move(readable);
  writable_ = std::move(writable);
  watcher_.Watch(readable_.get(), MOJO_HANDLE_SIGNAL_READABLE,
                 MOJO_WATCH_CONDITION_SATISFIED,
                 base::BindRepeating(&MachineViewerSocket::Read,
                                     base::Unretained(this)));
  socket_->StartReceiving();
}

void MachineViewerSocket::OnDataFrame(
    bool finish,
    network::mojom::WebSocketMessageType type,
    uint64_t data_length) {
  if (type != network::mojom::WebSocketMessageType::CONTINUATION) {
    binary_ = type == network::mojom::WebSocketMessageType::BINARY;
    message_.clear();
    read_ = 0;
  }
  const size_t limit = binary_ ? kMaxFrameBytes : kMaxTextBytes;
  if (data_length > limit - message_.size()) {
    Close();
    return;
  }
  finished_ = finish;
  if (!data_length) {
    CompleteMessage();
    return;
  }
  message_.resize(message_.size() + data_length);
  client_receiver_.Pause();
  Read(MOJO_RESULT_OK, mojo::HandleSignalsState());
}

void MachineViewerSocket::Read(MojoResult, const mojo::HandleSignalsState&) {
  if (!readable_.is_valid() || read_ >= message_.size()) {
    return;
  }
  size_t got = 0;
  const MojoResult result = readable_->ReadData(
      MOJO_READ_DATA_FLAG_NONE, base::span(message_).subspan(read_), got);
  if (result == MOJO_RESULT_OK) {
    read_ += got;
  } else if (result != MOJO_RESULT_SHOULD_WAIT) {
    Close();
    return;
  }
  if (read_ < message_.size()) {
    watcher_.ArmOrNotify();
    return;
  }
  client_receiver_.Resume();
  CompleteMessage();
}

void MachineViewerSocket::CompleteMessage() {
  if (!finished_) {
    return;
  }
  std::vector<uint8_t> message;
  message.swap(message_);
  read_ = 0;
  // Text messages announce the surface; the pictures are binary.
  if (binary_) {
    on_frame_.Run(std::move(message));
  }
}

void MachineViewerSocket::OnDropChannel(bool was_clean,
                                        uint16_t code,
                                        const std::string& reason) {
  Close();
}

void MachineViewerSocket::OnClosingHandshake() {}

void MachineViewerSocket::Close() {
  handshake_receiver_.reset();
  client_receiver_.reset();
  socket_.reset();
  watcher_.Cancel();
  readable_.reset();
  writable_.reset();
  message_.clear();
  read_ = 0;
  if (closed_) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, std::move(closed_));
  }
}

MachineViewer::Connection::Connection() = default;
MachineViewer::Connection::~Connection() = default;

MachineViewer::MachineViewer(Delegate* delegate)
    : delegate_(delegate),
      pump_(base::BindRepeating(&MachineViewer::ShowFrame,
                                base::Unretained(this))) {}

MachineViewer::~MachineViewer() = default;

// static
base::TimeDelta& MachineViewer::renew_every() {
  // A ticket lasts 300 s.
  static base::TimeDelta every = base::Seconds(270);
  return every;
}

void MachineViewer::Connect(network::mojom::NetworkContext* context,
                            const GURL& url,
                            const std::string& ticket) {
  retry_timer_.Stop();
  // The network service takes another address, or a ticket that is no
  // subprotocol, as a broken message from this process: it closes the socket
  // and writes a crash dump (a build with DCHECKs stops).
  if (!context || !url.is_valid() || !url.SchemeIs(url::kWssScheme) ||
      !IsMachineToken(ticket, kMaxTicketLength)) {
    RetryLater();
    return;
  }
  // The one that delivers stays until the new one does.
  if (current_ && current_->delivered) {
    previous_ = std::move(current_);
  }
  current_ = std::make_unique<Connection>();
  current_->id = ++next_id_;
  current_->socket = std::make_unique<MachineViewerSocket>(
      base::BindRepeating(&MachineViewer::OnFrame, base::Unretained(this),
                          current_->id),
      base::BindOnce(&MachineViewer::OnClosed, weak_factory_.GetWeakPtr(),
                     current_->id));
  current_->socket->Connect(context, url, ticket);
  renew_timer_.Start(FROM_HERE, renew_every(),
                     base::BindOnce(&MachineViewer::RequestTicket,
                                    base::Unretained(this)));
}

void MachineViewer::RetryLater() {
  retry_timer_.Start(FROM_HERE, kRetryAfter,
                     base::BindOnce(&MachineViewer::RequestTicket,
                                    base::Unretained(this)));
}

void MachineViewer::RequestTicket() {
  delegate_->RequestViewerTicket();
}

void MachineViewer::OnFrame(int id, std::vector<uint8_t> frame) {
  if (current_ && current_->id == id) {
    current_->delivered = true;
    previous_.reset();
  } else if (!previous_ || previous_->id != id) {
    return;
  }
  pump_.Push(std::move(frame));
}

void MachineViewer::OnClosed(int id) {
  if (current_ && current_->id == id) {
    // A new one that failed leaves the one that still delivers.
    current_ = std::move(previous_);
    renew_timer_.Stop();
    RetryLater();
  } else if (previous_ && previous_->id == id) {
    previous_.reset();
  }
}

void MachineViewer::ShowFrame(std::vector<uint8_t> frame,
                              base::OnceClosure shown) {
  // Also when the page went away without an answer, and never from inside
  // that.
  delegate_->ShowViewerFrame(
      std::move(frame),
      mojo::WrapCallbackWithDefaultInvokeIfNotRun(
          base::BindPostTaskToCurrentDefault(std::move(shown))));
}

}  // namespace cloud_chrome::machines
