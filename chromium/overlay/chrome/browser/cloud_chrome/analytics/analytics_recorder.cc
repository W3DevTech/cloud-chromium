// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"

#include "base/check_op.h"

namespace cloud_chrome::analytics {
namespace {

RecorderSink* g_sink = nullptr;

}  // namespace

void SetRecorderSink(RecorderSink* sink) {
  g_sink = sink;
}

RecorderSink* GetRecorderSink() {
  return g_sink;
}

void Record(Event event) {
  if (event == Event::kAppError || event == Event::kAppStarted ||
      event == Event::kAppUpdated) {
    // These carry data that only the service and RecordError() supply.
    DCHECK(false) << "Record() is for events without data";
    return;
  }
  if (g_sink) {
    g_sink->RecordEvent(event, std::nullopt);
  }
}

void RecordError(ErrorCode code) {
  if (g_sink) {
    g_sink->RecordEvent(Event::kAppError, code);
  }
}

ScopedRecorderSink::ScopedRecorderSink(RecorderSink* sink)
    : previous_(g_sink) {
  g_sink = sink;
}

ScopedRecorderSink::~ScopedRecorderSink() {
  g_sink = previous_;
}

}  // namespace cloud_chrome::analytics
