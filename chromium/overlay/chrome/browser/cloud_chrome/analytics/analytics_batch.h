// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_BATCH_H_
#define CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_BATCH_H_

#include <optional>
#include <string>
#include <string_view>

#include "base/containers/span.h"
#include "chrome/browser/cloud_chrome/analytics/analytics_allowlist.h"
#include "url/gurl.h"

namespace cloud_chrome::analytics {

// One event as the rest of the browser reports it. There is no place for text:
// an event is a name from the allowlist, and at most a fixed error code or the
// previous version number.
struct EventRecord {
  Event event = Event::kAppStarted;
  // Required for kAppError, forbidden for every other event.
  std::optional<ErrorCode> error_code;
  // Required for kAppUpdated, forbidden for every other event. A four-part
  // version number.
  std::string previous_version;
};

// Four numbers separated by dots, no leading zeros, nothing else (the shape of
// `app_version` and `previous_version`).
bool IsValidVersion(std::string_view version);

// A lowercase version 4 UUID: the shape of the random analytics id.
bool IsValidAnalyticsId(std::string_view id);

// One of kOsValues.
bool IsValidOs(std::string_view os);

// The operating system family of this build: "linux", "mac", "windows" or
// "other".
std::string_view CurrentOs();

// True when `record` has exactly what its event allows: an error code on
// kAppError and nowhere else, a valid previous version on kAppUpdated and
// nowhere else.
bool IsValidRecord(const EventRecord& record);

// The request body for the launcher, or nullopt when anything is not allowed:
// an invalid id, version or os, more than kMaxEventsPerRequest events, a record
// that does not match its event, no events, or a body over kMaxBodyBytes. The
// body is
//   {"id": ..., "context": "user", "events": [{"event": ..., "properties": {...}}]}
// and holds every property of every event as the allowlist lists it, nothing
// else.
std::optional<std::string> BuildRequestBody(
    std::string_view id,
    std::string_view app_version,
    std::string_view os,
    base::span<const EventRecord> records);

// Whether the browser may send to `url`: the launcher's ingest path, over https
// (plain http only for a loopback host, which tests use), with no credentials,
// query or fragment.
bool IsAllowedIngestUrl(const GURL& url);

// `origin` + kIngestPath, or an empty URL when `origin` is not a bare https
// (or loopback http) origin.
GURL IngestUrlForOrigin(const GURL& origin);

}  // namespace cloud_chrome::analytics

#endif  // CHROME_BROWSER_CLOUD_CHROME_ANALYTICS_ANALYTICS_BATCH_H_
