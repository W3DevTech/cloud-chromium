// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_crash_observer.h"

#include "base/process/kill.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "content/public/browser/child_process_termination_info.h"

namespace cloud_chrome::analytics {

AnalyticsCrashObserver::AnalyticsCrashObserver() {
  gpu_observation_.Observe(content::GpuDataManager::GetInstance());
}

AnalyticsCrashObserver::~AnalyticsCrashObserver() = default;

void AnalyticsCrashObserver::OnGpuProcessCrashed() {
  RecordError(ErrorCode::kGpuProcessCrashed);
}

void AnalyticsCrashObserver::OnRenderProcessHostCreated(
    content::RenderProcessHost* process_host) {
  // A host is announced again when it gets a new process after a crash.
  if (!host_observations_.IsObservingSource(process_host)) {
    host_observations_.AddObservation(process_host);
  }
}

void AnalyticsCrashObserver::RenderProcessExited(
    content::RenderProcessHost* host,
    const content::ChildProcessTerminationInfo& info) {
  if (info.status == base::TERMINATION_STATUS_PROCESS_CRASHED ||
      info.status == base::TERMINATION_STATUS_ABNORMAL_TERMINATION) {
    RecordError(ErrorCode::kRendererCrashed);
  }
}

void AnalyticsCrashObserver::RenderProcessHostDestroyed(
    content::RenderProcessHost* host) {
  host_observations_.RemoveObservation(host);
}

}  // namespace cloud_chrome::analytics
