// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_NETWORK_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_NETWORK_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/machines/machine_key_verifier.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "url/gurl.h"

namespace network {
class SharedURLLoaderFactory;
class SimpleURLLoader;
}  // namespace network

namespace cloud_chrome::machines {

// Why this browser does not use own computers at all, or empty. Started with a
// switch that turns certificate checks off, the network service would send to
// a computer whose key was refused.
std::string OwnMachinesRefusal();

// Says whether Tailscale is on here: whether this computer has an address of
// its range. Asked before a machine is tried.
void CheckTailscale(const std::string& host,
                    base::OnceCallback<void(bool on)> callback);

// How one machine is reached. Pairing and the credentials use this; unit tests
// stand in for it.
class MachineTransport {
 public:
  struct Response {
    Response();
    Response(int status, std::string body);
    Response(const Response&);
    ~Response();

    // The HTTP status, or -1 without an answer.
    int status = -1;
    std::string body;
  };
  using ResponseCallback = base::OnceCallback<void(Response)>;

  virtual ~MachineTransport() = default;

  // https://address:port
  virtual const GURL& origin() const = 0;
  // The key this transport accepts; empty until a typed address answered.
  virtual std::string machine_id() const = 0;
  // True when the last request that ended found another computer at the
  // address.
  virtual bool refused_other_key() const = 0;
  // How a request made with loader_factory() ended. Fetch() does this itself.
  virtual void Completed(int net_error) {}

  // A GET without `body`, else a POST of that JSON. `bearer` may be empty.
  virtual void Fetch(const std::string& path,
                     const std::string& bearer,
                     std::optional<std::string> body,
                     base::TimeDelta timeout,
                     ResponseCallback callback) = 0;
  // For requests and sockets of the caller. Null when own machines are refused.
  virtual scoped_refptr<network::SharedURLLoaderFactory> loader_factory() = 0;
  virtual network::mojom::NetworkContext* network_context() = 0;
};

// A machine's own network context: its key check on every connection, no
// cookies, no cache, no proxy and no redirects. Made on first use and again
// after the network service went away.
class MachineNetwork : public MachineTransport {
 public:
  MachineNetwork(const std::string& host,
                 uint16_t port,
                 const std::string& machine_id);
  MachineNetwork(const MachineNetwork&) = delete;
  MachineNetwork& operator=(const MachineNetwork&) = delete;
  ~MachineNetwork() override;

  // MachineTransport:
  const GURL& origin() const override;
  std::string machine_id() const override;
  bool refused_other_key() const override;
  void Completed(int net_error) override;
  void Fetch(const std::string& path,
             const std::string& bearer,
             std::optional<std::string> body,
             base::TimeDelta timeout,
             ResponseCallback callback) override;
  scoped_refptr<network::SharedURLLoaderFactory> loader_factory() override;
  network::mojom::NetworkContext* network_context() override;
  // How many network contexts were made: more than one only after one died.
  int contexts_for_testing() const { return contexts_; }

 private:
  struct Request;

  void Disconnected();
  void OnFetched(int id, std::optional<std::string> body);

  const GURL origin_;
  MachineKeyVerifier verifier_;
  bool refused_other_key_ = false;
  int contexts_ = 0;
  mojo::Remote<network::mojom::NetworkContext> context_;
  scoped_refptr<network::SharedURLLoaderFactory> factory_;
  int next_id_ = 0;
  std::map<int, std::unique_ptr<Request>> requests_;
  base::WeakPtrFactory<MachineNetwork> weak_factory_{this};
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_NETWORK_H_
