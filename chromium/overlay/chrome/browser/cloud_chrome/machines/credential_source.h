// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_CREDENTIAL_SOURCE_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_CREDENTIAL_SOURCE_H_

#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/scoped_refptr.h"
#include "url/gurl.h"

namespace network {
class SharedURLLoaderFactory;
namespace mojom {
class NetworkContext;
}  // namespace mojom
}  // namespace network

namespace cloud_chrome::machines {

// What a session needs to reach a cloud or own computer.
struct Credentials {
  GURL origin;
  std::string bearer;
  // Set instead of the above when there are none, in words for the person.
  std::string error;
};

// Where a session with one computer gets its credentials: the launcher for the
// hosted computer, the pairing for an own one.
class CredentialSource {
 public:
  using Callback = base::OnceCallback<void(Credentials)>;

  virtual ~CredentialSource() = default;

  virtual void Get(Callback callback) = 0;
  // The factory every request must go through. Null when there is none.
  virtual scoped_refptr<network::SharedURLLoaderFactory> loader_factory() = 0;
  // For a socket of the browser process; null for the hosted computer, whose
  // picture the page fetches itself.
  virtual network::mojom::NetworkContext* network_context();
  // False once `bearer` must not be used again. Asked before each use.
  virtual bool IsCurrent(const std::string& bearer);
  // The computer refused `bearer`; a newer one is kept.
  virtual void Refused(const std::string& bearer);
  // Milliseconds since the Unix epoch on that computer.
  virtual double NowMs();
  // After it refused a deadline.
  virtual void RefreshClock();
  // The computer's name; empty for the hosted one.
  virtual std::string name();
  // Why it gave no answer, in words for the person.
  virtual std::string NoAnswerText();
  // How a request to it ended, before NoAnswerText() is asked for it.
  virtual void Completed(int net_error);
  // A place for one request that the computer holds open, given up with the
  // returned object. Nullopt when there is none left: ask without waiting.
  virtual std::optional<base::ScopedClosureRunner> HoldLongPoll();
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_CREDENTIAL_SOURCE_H_
