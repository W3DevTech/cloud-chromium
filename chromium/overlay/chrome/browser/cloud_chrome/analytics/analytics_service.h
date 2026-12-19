// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_SERVICE_H_
#define CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_SERVICE_H_

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_batch.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_consent.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_eligibility.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_recorder.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_sender.h"
#include "url/gurl.h"

class PrefService;

namespace network {
class SharedURLLoaderFactory;
}  // namespace network

namespace cloud_chrome::analytics {

// Opt-in usage statistics for the browser (see /privacy/ on the site).
//
// Three gates stand between an event and the network, and the first one that
// says no ends it:
//
//   1. This run is not a cloud sandbox or a test run (EvaluateEligibility: any
//      automation or test switch, CI variables). Decided once at start.
//   2. The person said yes (AnalyticsConsent). Default no, also for profiles
//      that existed before this feature.
//   3. The event is on the allowlist and the batch is built from the
//      allowlist's own enums (BuildRequestBody); the destination is the
//      launcher's ingest path (AnalyticsSender).
//
// RecordEvent() checks gates 1 and 2 before it stores anything, and the batch
// check repeats them right before a request is made, so an answer of "no" that
// arrives while events are waiting also empties the queue. Events wait in
// memory only, never on disk, and are sent in batches of at most ten, at most
// ten requests a minute. A batch that fails is dropped, not repeated.
class AnalyticsService : public RecorderSink {
 public:
  // Everything the service needs from its surroundings. Production fills it in
  // from the browser process (see analytics_browser.h); tests pass fakes.
  struct Options {
    Options();
    Options(Options&&);
    Options& operator=(Options&&);
    ~Options();

    raw_ptr<PrefService> local_state;
    scoped_refptr<network::SharedURLLoaderFactory> url_loader_factory;
    // The launcher's origin; events go to its ingest path.
    GURL launcher_origin;
    std::string app_version;
    std::string os;
    Eligibility eligibility;
    // How long the first events wait before a request (to batch what happens
    // around startup), and the least time between two requests.
    base::TimeDelta flush_delay = base::Seconds(20);
    base::TimeDelta min_send_interval = base::Seconds(8);
  };

  class Observer : public base::CheckedObserver {
   public:
    // The answer, the id or whether this run may send changed.
    virtual void OnAnalyticsStateChanged() = 0;
  };

  // Something that lives and dies with the service (the crash observers).
  class Helper {
   public:
    virtual ~Helper() = default;
  };

  // The prompt that asks the person (the UI layer's object, owned here so it
  // lives and dies with the service).
  class PromptHost : public Helper {
   public:
    ~PromptHost() override = default;
  };

  static constexpr size_t kMaxQueuedEvents = 40;
  static constexpr base::TimeDelta kRateLimitedPause = base::Minutes(5);
  static constexpr base::TimeDelta kFailurePause = base::Minutes(10);
  static constexpr int kFailuresBeforePause = 3;
  // The same error code is reported at most once in this time.
  static constexpr base::TimeDelta kErrorRepeatInterval = base::Minutes(30);

  AnalyticsService();
  AnalyticsService(const AnalyticsService&) = delete;
  AnalyticsService& operator=(const AnalyticsService&) = delete;
  ~AnalyticsService() override;

  // Starts the service: reads the stored answer, installs itself as the
  // recorder's sink, and (only when active) queues the start events. Safe to
  // call once.
  void Start(Options options);
  bool started() const { return !!consent_; }

  // Whether this run may ever send (gate 1) and whether the person agreed.
  bool eligible() const { return eligibility_.allowed(); }
  const Eligibility& eligibility() const { return eligibility_; }
  bool answered() const;
  bool enabled() const;
  // Events are being collected: eligible and agreed.
  bool active() const;
  // The prompt should be shown: eligible and not yet answered.
  bool ShouldAsk() const;
  // The random id while enabled; empty otherwise (for the tests and the
  // privacy check; the UI never shows it).
  std::string id() const;

  // The person's answer from the prompt or the Settings switch. Yes is refused
  // (returns false) when this run is not eligible. No always works and always
  // deletes the id, empties the queue and abandons a request in flight.
  bool SetEnabled(bool enabled);

  // RecorderSink:
  void RecordEvent(Event event, std::optional<ErrorCode> error_code) override;

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

  void SetPromptHost(std::unique_ptr<PromptHost> host);
  PromptHost* prompt_host() { return prompt_host_.get(); }
  void AddHelper(std::unique_ptr<Helper> helper);

  // Tests.
  void SetEligibilityForTesting(Eligibility eligibility);
  void SetSendTimingForTesting(base::TimeDelta flush_delay,
                               base::TimeDelta min_send_interval);
  size_t queued_events_for_testing() const { return queue_.size(); }
  int requests_sent_for_testing() const { return requests_sent_; }

 private:
  void Enqueue(EventRecord record);
  void ScheduleFlush(base::TimeDelta delay);
  void Flush();
  void OnSent(size_t count, SendOutcome outcome);
  void ClearQueue();
  void NotifyObservers();
  void QueueStartEvents();

  std::unique_ptr<AnalyticsConsent> consent_;
  Options options_;
  Eligibility eligibility_;
  std::unique_ptr<AnalyticsSender> sender_;
  std::vector<EventRecord> queue_;
  std::map<ErrorCode, base::TimeTicks> last_error_report_;
  base::OneShotTimer flush_timer_;
  base::TimeTicks last_send_;
  base::TimeTicks paused_until_;
  int consecutive_failures_ = 0;
  int requests_sent_ = 0;
  bool sending_ = false;
  base::ObserverList<Observer> observers_;
  std::unique_ptr<PromptHost> prompt_host_;
  // Last: destroyed first.
  std::vector<std::unique_ptr<Helper>> helpers_;
};

}  // namespace cloud_chrome::analytics

#endif  // CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_SERVICE_H_
