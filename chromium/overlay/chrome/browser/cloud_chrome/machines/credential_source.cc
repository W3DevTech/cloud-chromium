// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/credential_source.h"

#include "base/time/time.h"

namespace cloud_chrome::machines {

network::mojom::NetworkContext* CredentialSource::network_context() {
  return nullptr;
}

bool CredentialSource::IsCurrent(const std::string& bearer) {
  return true;
}

void CredentialSource::Refused(const std::string& bearer) {}

double CredentialSource::NowMs() {
  return base::Time::Now().InMillisecondsFSinceUnixEpoch();
}

void CredentialSource::RefreshClock() {}

std::string CredentialSource::name() {
  return std::string();
}

std::string CredentialSource::NoAnswerText() {
  return std::string();
}

void CredentialSource::Completed(int net_error) {}

std::optional<base::ScopedClosureRunner> CredentialSource::HoldLongPoll() {
  return base::ScopedClosureRunner();
}

}  // namespace cloud_chrome::machines
