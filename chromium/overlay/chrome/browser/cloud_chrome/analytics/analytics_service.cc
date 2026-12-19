// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_service.h"

#include <algorithm>
#include <utility>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/time/time.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"

namespace cloud_chrome::analytics {

AnalyticsService::Options::Options() = default;
AnalyticsService::Options::Options(Options&&) = default;
AnalyticsService::Options& AnalyticsService::Options::operator=(Options&&) =
    default;
AnalyticsService::Options::~Options() = default;

AnalyticsService::AnalyticsService() = default;

AnalyticsService::~AnalyticsService() {
  if (GetRecorderSink() == this) {
    SetRecorderSink(nullptr);
  }
}

void AnalyticsService::Start(Options options) {
  if (started()) {
    return;
  }
  options_ = std::move(options);
  eligibility_ = options_.eligibility;
  consent_ = std::make_unique<AnalyticsConsent>(options_.local_state);
  sender_ = std::make_unique<AnalyticsSender>(
      options_.url_loader_factory, IngestUrlForOrigin(options_.launcher_origin));
  SetRecorderSink(this);
  if (active()) {
    QueueStartEvents();
  }
}

bool AnalyticsService::answered() const {
  return consent_ && consent_->answered();
}

bool AnalyticsService::enabled() const {
  return consent_ && consent_->enabled();
}

bool AnalyticsService::active() const {
  return eligible() && enabled() && IsValidVersion(options_.app_version) &&
         IsValidOs(options_.os);
}

bool AnalyticsService::ShouldAsk() const {
  return started() && eligible() && !answered();
}

std::string AnalyticsService::id() const {
  return consent_ ? consent_->id() : std::string();
}

bool AnalyticsService::SetEnabled(bool enabled) {
  if (!started()) {
    return false;
  }
  if (enabled) {
    if (!eligible()) {
      return false;
    }
    const bool was_enabled = consent_->enabled();
    consent_->Enable();
    if (!was_enabled) {
      // Counts this session as started now that the person has agreed.
      QueueStartEvents();
    }
  } else {
    consent_->Disable();
    ClearQueue();
    last_error_report_.clear();
    consecutive_failures_ = 0;
    paused_until_ = base::TimeTicks();
  }
  NotifyObservers();
  return true;
}

void AnalyticsService::QueueStartEvents() {
  if (!active()) {
    return;
  }
  const std::string previous = consent_->last_version();
  if (!previous.empty() && previous != options_.app_version &&
      IsValidVersion(previous)) {
    EventRecord updated;
    updated.event = Event::kAppUpdated;
    updated.previous_version = previous;
    Enqueue(std::move(updated));
  }
  EventRecord started;
  started.event = Event::kAppStarted;
  Enqueue(std::move(started));
  consent_->SetLastVersion(options_.app_version);
}

void AnalyticsService::RecordEvent(Event event,
                                   std::optional<ErrorCode> error_code) {
  // Gates 1 and 2, before anything is stored.
  if (!active()) {
    return;
  }
  EventRecord record;
  record.event = event;
  record.error_code = error_code;
  if (event == Event::kAppUpdated || !IsValidRecord(record)) {
    return;
  }
  if (event == Event::kAppError) {
    const base::TimeTicks now = base::TimeTicks::Now();
    auto last = last_error_report_.find(*error_code);
    if (last != last_error_report_.end() &&
        now - last->second < kErrorRepeatInterval) {
      return;
    }
    last_error_report_[*error_code] = now;
  }
  Enqueue(std::move(record));
}

void AnalyticsService::Enqueue(EventRecord record) {
  if (!active() || queue_.size() >= kMaxQueuedEvents) {
    return;
  }
  queue_.push_back(std::move(record));
  const base::TimeDelta wait =
      queue_.size() >= kMaxEventsPerRequest ? base::TimeDelta()
                                            : options_.flush_delay;
  ScheduleFlush(wait);
}

void AnalyticsService::ScheduleFlush(base::TimeDelta delay) {
  if (sending_) {
    return;  // OnSent() schedules the next one.
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  base::TimeTicks at = now + delay;
  if (!last_send_.is_null()) {
    at = std::max(at, last_send_ + options_.min_send_interval);
  }
  at = std::max(at, paused_until_);
  // Never push a flush that is already due further out.
  if (flush_timer_.IsRunning() && flush_timer_.desired_run_time() <= at) {
    return;
  }
  flush_timer_.Start(FROM_HERE, std::max(at - now, base::TimeDelta()),
                     base::BindOnce(&AnalyticsService::Flush,
                                    base::Unretained(this)));
}

void AnalyticsService::Flush() {
  // Gates 1 and 2 again, right before a request exists.
  if (!active()) {
    ClearQueue();
    return;
  }
  if (sending_ || queue_.empty()) {
    return;
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  if (now < paused_until_) {
    ScheduleFlush(base::TimeDelta());
    return;
  }
  const size_t count = std::min(queue_.size(), kMaxEventsPerRequest);
  std::optional<std::string> body =
      BuildRequestBody(consent_->id(), options_.app_version, options_.os,
                       base::span(queue_).first(count));
  queue_.erase(queue_.begin(), queue_.begin() + count);
  if (!body) {
    // Not something the allowlist can express: dropped, never repaired.
    if (!queue_.empty()) {
      ScheduleFlush(base::TimeDelta());
    }
    return;
  }
  sending_ = true;
  last_send_ = now;
  ++requests_sent_;
  sender_->Send(std::move(*body),
                base::BindOnce(&AnalyticsService::OnSent,
                               base::Unretained(this), count));
}

void AnalyticsService::OnSent(size_t count, SendOutcome outcome) {
  sending_ = false;
  const base::TimeTicks now = base::TimeTicks::Now();
  switch (outcome) {
    case SendOutcome::kSent:
    case SendOutcome::kRejected:
      consecutive_failures_ = 0;
      break;
    case SendOutcome::kRateLimited:
      paused_until_ = now + kRateLimitedPause;
      break;
    case SendOutcome::kFailed:
    case SendOutcome::kRefused:
      if (++consecutive_failures_ >= kFailuresBeforePause) {
        paused_until_ = now + kFailurePause;
        consecutive_failures_ = 0;
      }
      break;
  }
  if (!queue_.empty()) {
    ScheduleFlush(options_.flush_delay);
  }
}

void AnalyticsService::ClearQueue() {
  queue_.clear();
  flush_timer_.Stop();
  if (sender_) {
    sender_->Cancel();
  }
  sending_ = false;
}

void AnalyticsService::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void AnalyticsService::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

void AnalyticsService::NotifyObservers() {
  for (Observer& observer : observers_) {
    observer.OnAnalyticsStateChanged();
  }
}

void AnalyticsService::SetPromptHost(std::unique_ptr<PromptHost> host) {
  prompt_host_ = std::move(host);
}

void AnalyticsService::AddHelper(std::unique_ptr<Helper> helper) {
  helpers_.push_back(std::move(helper));
}

void AnalyticsService::SetSendTimingForTesting(
    base::TimeDelta flush_delay,
    base::TimeDelta min_send_interval) {
  options_.flush_delay = flush_delay;
  options_.min_send_interval = min_send_interval;
}

void AnalyticsService::SetEligibilityForTesting(Eligibility eligibility) {
  eligibility_ = std::move(eligibility);
  if (!eligible()) {
    ClearQueue();
  }
  NotifyObservers();
}

}  // namespace cloud_chrome::analytics
