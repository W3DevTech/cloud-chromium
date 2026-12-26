// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_VIEWER_SOCKET_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_VIEWER_SOCKET_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/system/data_pipe.h"
#include "mojo/public/cpp/system/simple_watcher.h"
#include "services/network/public/mojom/websocket.mojom.h"
#include "url/gurl.h"

namespace network::mojom {
class NetworkContext;
}  // namespace network::mojom

namespace cloud_chrome::machines {

// Hands the page one frame at a time. While it shows one, only the newest of
// the others waits, so a slow page skips frames and never falls behind.
class FramePump {
 public:
  using Show = base::RepeatingCallback<void(std::vector<uint8_t> frame,
                                            base::OnceClosure shown)>;

  explicit FramePump(Show show);
  FramePump(const FramePump&) = delete;
  FramePump& operator=(const FramePump&) = delete;
  ~FramePump();

  void Push(std::vector<uint8_t> frame);
  // For another page: nothing is waited for any more.
  void Reset();

 private:
  void Send(std::vector<uint8_t> frame);
  void OnShown();

  const Show show_;
  bool showing_ = false;
  std::optional<std::vector<uint8_t>> waiting_;
  base::WeakPtrFactory<FramePump> weak_factory_{this};
};

// One connection to a machine's `/viewer/ws`, held by the browser process. It
// reads all the time, so that nothing piles up on the way.
class MachineViewerSocket : public network::mojom::WebSocketHandshakeClient,
                            public network::mojom::WebSocketClient {
 public:
  using FrameCallback =
      base::RepeatingCallback<void(std::vector<uint8_t> frame)>;

  // `closed` is posted, never called from inside.
  MachineViewerSocket(FrameCallback on_frame, base::OnceClosure closed);
  MachineViewerSocket(const MachineViewerSocket&) = delete;
  MachineViewerSocket& operator=(const MachineViewerSocket&) = delete;
  ~MachineViewerSocket() override;

  void Connect(network::mojom::NetworkContext* context,
               const GURL& url,
               const std::string& ticket);

 private:
  // network::mojom::WebSocketHandshakeClient:
  void OnOpeningHandshakeStarted(
      network::mojom::WebSocketHandshakeRequestPtr request) override;
  void OnFailure(const std::string& message,
                 int32_t net_error,
                 int32_t response_code) override;
  void OnConnectionEstablished(
      mojo::PendingRemote<network::mojom::WebSocket> socket,
      mojo::PendingReceiver<network::mojom::WebSocketClient> client_receiver,
      network::mojom::WebSocketHandshakeResponsePtr response,
      mojo::ScopedDataPipeConsumerHandle readable,
      mojo::ScopedDataPipeProducerHandle writable) override;

  // network::mojom::WebSocketClient:
  void OnDataFrame(bool finish,
                   network::mojom::WebSocketMessageType type,
                   uint64_t data_length) override;
  void OnDropChannel(bool was_clean,
                     uint16_t code,
                     const std::string& reason) override;
  void OnClosingHandshake() override;

  void Read(MojoResult result, const mojo::HandleSignalsState& state);
  void CompleteMessage();
  void Close();

  const FrameCallback on_frame_;
  base::OnceClosure closed_;

  mojo::Receiver<network::mojom::WebSocketHandshakeClient> handshake_receiver_{
      this};
  mojo::Receiver<network::mojom::WebSocketClient> client_receiver_{this};
  mojo::Remote<network::mojom::WebSocket> socket_;
  mojo::ScopedDataPipeConsumerHandle readable_;
  mojo::ScopedDataPipeProducerHandle writable_;
  mojo::SimpleWatcher watcher_;

  // The message being read.
  std::vector<uint8_t> message_;
  size_t read_ = 0;
  bool binary_ = false;
  bool finished_ = false;
};

// The picture of one tab on an own computer: a ticket at a time opens a
// socket, the previous one stays until the new one delivers, and tickets are
// renewed before the machine ends them.
class MachineViewer {
 public:
  class Delegate {
   public:
    // Asks the machine for a ticket, for the next Connect().
    virtual void RequestViewerTicket() = 0;
    // `shown` runs once the frame is drawn or dropped.
    virtual void ShowViewerFrame(std::vector<uint8_t> frame,
                                 base::OnceClosure shown) = 0;

   protected:
    virtual ~Delegate() = default;
  };

  // Shortened by tests.
  static base::TimeDelta& renew_every();

  explicit MachineViewer(Delegate* delegate);
  MachineViewer(const MachineViewer&) = delete;
  MachineViewer& operator=(const MachineViewer&) = delete;
  ~MachineViewer();

  // `url` is wss://address:port/viewer/ws; `context` the machine's own. Without
  // a usable address or ticket, as while the session connects again, it only
  // asks again shortly.
  void Connect(network::mojom::NetworkContext* context,
               const GURL& url,
               const std::string& ticket);
  // No ticket or no connection: ask again shortly.
  void RetryLater();
  // The number of the newest socket once it delivered a picture, else 0.
  int delivering_socket_for_testing() const {
    return current_ && current_->delivered ? current_->id : 0;
  }

 private:
  struct Connection {
    Connection();
    ~Connection();
    int id = 0;
    bool delivered = false;
    std::unique_ptr<MachineViewerSocket> socket;
  };

  void OnFrame(int id, std::vector<uint8_t> frame);
  void OnClosed(int id);
  void RequestTicket();
  void ShowFrame(std::vector<uint8_t> frame, base::OnceClosure shown);

  const raw_ptr<Delegate> delegate_;
  FramePump pump_;
  std::unique_ptr<Connection> current_;
  std::unique_ptr<Connection> previous_;
  int next_id_ = 0;
  base::OneShotTimer renew_timer_;
  base::OneShotTimer retry_timer_;
  base::WeakPtrFactory<MachineViewer> weak_factory_{this};
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_VIEWER_SOCKET_H_
