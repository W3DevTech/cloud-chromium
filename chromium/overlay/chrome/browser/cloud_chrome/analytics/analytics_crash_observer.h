// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_CRASH_OBSERVER_H_
#define CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_CRASH_OBSERVER_H_

#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_service.h"
#include "content/public/browser/gpu_data_manager.h"
#include "content/public/browser/gpu_data_manager_observer.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/render_process_host_creation_observer.h"
#include "content/public/browser/render_process_host_observer.h"

namespace cloud_chrome::analytics {

// Reports a crashed GPU process and a crashed renderer as fixed error codes
// (GPU_PROCESS_CRASHED, RENDERER_CRASHED). A renderer that was killed (the
// person closed a tab, the system ran out of memory) is not a crash and is not
// reported. Nothing about the page that crashed is read.
class AnalyticsCrashObserver final
    : public AnalyticsService::Helper,
      public content::GpuDataManagerObserver,
      public content::RenderProcessHostCreationObserver,
      public content::RenderProcessHostObserver {
 public:
  AnalyticsCrashObserver();
  AnalyticsCrashObserver(const AnalyticsCrashObserver&) = delete;
  AnalyticsCrashObserver& operator=(const AnalyticsCrashObserver&) = delete;
  ~AnalyticsCrashObserver() override;

  // content::GpuDataManagerObserver:
  void OnGpuProcessCrashed() override;

  // content::RenderProcessHostCreationObserver:
  void OnRenderProcessHostCreated(
      content::RenderProcessHost* process_host) override;

  // content::RenderProcessHostObserver:
  void RenderProcessExited(
      content::RenderProcessHost* host,
      const content::ChildProcessTerminationInfo& info) override;
  void RenderProcessHostDestroyed(content::RenderProcessHost* host) override;

 private:
  base::ScopedObservation<content::GpuDataManager,
                          content::GpuDataManagerObserver>
      gpu_observation_{this};
  base::ScopedMultiSourceObservation<content::RenderProcessHost,
                                     content::RenderProcessHostObserver>
      host_observations_{this};
};

}  // namespace cloud_chrome::analytics

#endif  // CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_CRASH_OBSERVER_H_
