// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_control_backend.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_service.h"

namespace cloud_chrome::local_agent {

LocalAgentControlBackend::LocalAgentControlBackend(
    base::WeakPtr<LocalAgentService> service,
    std::string session_id)
    : service_(std::move(service)), session_id_(std::move(session_id)) {}

LocalAgentControlBackend::~LocalAgentControlBackend() = default;

void LocalAgentControlBackend::RequestTakeover() {
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&LocalAgentService::TakeOver, service_, session_id_));
}

void LocalAgentControlBackend::RequestHandBack() {
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&LocalAgentService::HandBack, service_, session_id_));
}

void LocalAgentControlBackend::RequestStop() {
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&LocalAgentService::Stop, service_, session_id_));
}

void LocalAgentControlBackend::ReportWindow(bool watching,
                                            bool reduced_motion) {
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&LocalAgentService::SetWatched, service_,
                                session_id_, watching));
}

void LocalAgentControlBackend::ReportPresented(const std::string& action_id) {}

}  // namespace cloud_chrome::local_agent
