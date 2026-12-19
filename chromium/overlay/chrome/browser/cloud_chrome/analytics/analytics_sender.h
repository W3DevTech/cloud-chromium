// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_SENDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_SENDER_H_

#include <memory>
#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "url/gurl.h"

namespace network {
class SharedURLLoaderFactory;
class SimpleURLLoader;
}  // namespace network

namespace cloud_chrome::analytics {

// How a request ended.
enum class SendOutcome {
  // The launcher took the batch (any 2xx).
  kSent,
  // 429: the launcher asked us to slow down.
  kRateLimited,
  // Another 4xx: the launcher refused the batch. It is not sent again.
  kRejected,
  // The network failed, the answer took too long or was a 5xx. The batch is
  // not sent again.
  kFailed,
  // Nothing was sent: the destination is not the launcher's ingest path, or
  // the body is not what the allowlist builds.
  kRefused,
};

// Posts one batch to the launcher, and nowhere else. The destination is fixed
// when the sender is made and must be the launcher's ingest path (see
// IsAllowedIngestUrl): anything else is refused before a request exists.
//
// The request carries a JSON body and one marker header (the context). It has
// no cookies, no credentials, no referrer, no cache and follows no redirect. It
// is never repeated: a batch that failed is dropped by the caller.
class AnalyticsSender {
 public:
  using Callback = base::OnceCallback<void(SendOutcome)>;

  AnalyticsSender(scoped_refptr<network::SharedURLLoaderFactory> factory,
                  const GURL& ingest_url);
  AnalyticsSender(const AnalyticsSender&) = delete;
  AnalyticsSender& operator=(const AnalyticsSender&) = delete;
  ~AnalyticsSender();

  const GURL& url() const { return url_; }
  bool busy() const { return !!loader_; }

  // Sends `body` unless busy (then the callback runs with kRefused). `callback`
  // may run before this returns.
  void Send(std::string body, Callback callback);

  // Abandons a request in flight without calling back.
  void Cancel();

 private:
  void OnComplete(Callback callback, std::optional<std::string> body);

  scoped_refptr<network::SharedURLLoaderFactory> factory_;
  GURL url_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  base::WeakPtrFactory<AnalyticsSender> weak_factory_{this};
};

}  // namespace cloud_chrome::analytics

#endif  // CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_SENDER_H_
