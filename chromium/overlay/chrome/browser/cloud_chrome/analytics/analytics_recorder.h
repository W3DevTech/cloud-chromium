// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_RECORDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_RECORDER_H_

#include <optional>

#include "base/memory/raw_ptr.h"

#include "chrome/browser/cloud_chrome/analytics/analytics_allowlist.h"

namespace cloud_chrome::analytics {

// Where the rest of the browser reports what happened. Every instrumentation
// point calls Record() or RecordError() and nothing else: there is no way to
// attach text, a URL or a name, because the only arguments are the allowlist's
// own enums.
//
// Record() does nothing at all unless a sink is installed, and the sink
// (AnalyticsService) drops the event unless the person has agreed and this is
// not a sandbox or test run. Code that records therefore needs no check of its
// own, and a build or test without the service records nothing.
//
// The sink is installed and removed on the UI thread, which is also the only
// thread that may record.
class RecorderSink {
 public:
  virtual ~RecorderSink() = default;
  virtual void RecordEvent(Event event,
                           std::optional<ErrorCode> error_code) = 0;
};

// Installs `sink` (or removes it with nullptr). One sink at a time.
void SetRecorderSink(RecorderSink* sink);
RecorderSink* GetRecorderSink();

// Something happened that has no data: a Space was created, the command bar was
// used, a tab was moved, an agent task ended, the person took over. Not for
// kAppStarted, kAppUpdated or kAppError (the service and RecordError own
// those).
void Record(Event event);

// Something failed. The code is the whole report.
void RecordError(ErrorCode code);

// Installs a sink for the life of the object (tests).
class ScopedRecorderSink {
 public:
  explicit ScopedRecorderSink(RecorderSink* sink);
  ScopedRecorderSink(const ScopedRecorderSink&) = delete;
  ScopedRecorderSink& operator=(const ScopedRecorderSink&) = delete;
  ~ScopedRecorderSink();

 private:
  raw_ptr<RecorderSink> previous_;
};

}  // namespace cloud_chrome::analytics

#endif  // CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_RECORDER_H_
