// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/analytics/analytics_batch.h"

#include <algorithm>
#include <utility>

#include "base/json/json_writer.h"
#include "base/strings/string_util.h"
#include "base/values.h"
#include "build/build_config.h"

namespace cloud_chrome::analytics {
namespace {

bool IsLowerHex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

bool IsLoopbackHost(std::string_view host) {
  return host == "127.0.0.1" || host == "localhost" || host == "[::1]";
}

}  // namespace

bool IsValidVersion(std::string_view version) {
  if (version.empty() || version.size() > kVersionMaxLength) {
    return false;
  }
  size_t part = 0;
  size_t digits = 0;
  bool leading_zero = false;
  for (size_t i = 0; i <= version.size(); ++i) {
    const bool end = i == version.size();
    if (end || version[i] == '.') {
      if (digits == 0 || digits > kVersionPartMaxDigits[part]) {
        return false;
      }
      if (leading_zero && digits > 1) {
        return false;
      }
      if (part == kVersionPartMaxDigits.size() - 1) {
        return end;
      }
      if (end) {
        return false;
      }
      ++part;
      digits = 0;
      leading_zero = false;
      continue;
    }
    if (version[i] < '0' || version[i] > '9') {
      return false;
    }
    if (digits == 0) {
      leading_zero = version[i] == '0';
    }
    ++digits;
  }
  return false;
}

bool IsValidAnalyticsId(std::string_view id) {
  // 8-4-4-4-12, version nibble 4, variant nibble 8, 9, a or b, lowercase hex.
  if (id.size() != 36) {
    return false;
  }
  for (size_t i = 0; i < id.size(); ++i) {
    const char c = id[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (c != '-') {
        return false;
      }
    } else if (!IsLowerHex(c)) {
      return false;
    }
  }
  if (id[14] != '4') {
    return false;
  }
  const char variant = id[19];
  return variant == '8' || variant == '9' || variant == 'a' || variant == 'b';
}

bool IsValidOs(std::string_view os) {
  return std::ranges::find(kOsValues, os) != kOsValues.end();
}

std::string_view CurrentOs() {
#if BUILDFLAG(IS_LINUX)
  return "linux";
#elif BUILDFLAG(IS_MAC)
  return "mac";
#elif BUILDFLAG(IS_WIN)
  return "windows";
#else
  return "other";
#endif
}

bool IsValidRecord(const EventRecord& record) {
  const bool wants_error = record.event == Event::kAppError;
  const bool wants_previous = record.event == Event::kAppUpdated;
  if (wants_error != record.error_code.has_value()) {
    return false;
  }
  if (wants_previous) {
    return IsValidVersion(record.previous_version);
  }
  return record.previous_version.empty();
}

std::optional<std::string> BuildRequestBody(
    std::string_view id,
    std::string_view app_version,
    std::string_view os,
    base::span<const EventRecord> records) {
  if (!IsValidAnalyticsId(id) || !IsValidVersion(app_version) ||
      !IsValidOs(os) || records.empty() ||
      records.size() > kMaxEventsPerRequest) {
    return std::nullopt;
  }
  base::ListValue events;
  for (const EventRecord& record : records) {
    if (!IsValidRecord(record)) {
      return std::nullopt;
    }
    base::DictValue properties;
    for (Property property : EventProperties(record.event)) {
      switch (property) {
        case Property::kAppVersion:
          properties.Set(PropertyName(property), std::string(app_version));
          break;
        case Property::kPreviousVersion:
          properties.Set(PropertyName(property), record.previous_version);
          break;
        case Property::kOs:
          properties.Set(PropertyName(property), std::string(os));
          break;
        case Property::kErrorCode:
          properties.Set(PropertyName(property),
                         std::string(ErrorCodeName(*record.error_code)));
          break;
      }
    }
    // Every property the allowlist lists for this event was filled in above,
    // and none that it does not list.
    if (properties.size() != EventProperties(record.event).size()) {
      return std::nullopt;
    }
    base::DictValue event;
    event.Set("event", std::string(EventName(record.event)));
    event.Set("properties", std::move(properties));
    events.Append(std::move(event));
  }
  base::DictValue body;
  body.Set("id", std::string(id));
  body.Set("context", kContextUser);
  body.Set("events", std::move(events));
  std::optional<std::string> json = base::WriteJson(body);
  if (!json || json->size() > kMaxBodyBytes) {
    return std::nullopt;
  }
  return json;
}

bool IsAllowedIngestUrl(const GURL& url) {
  if (!url.is_valid() || url.has_username() || url.has_password() ||
      url.has_query() || url.has_ref() || url.path() != kIngestPath) {
    return false;
  }
  if (url.SchemeIs("https")) {
    return !url.host().empty();
  }
  return url.SchemeIs("http") && IsLoopbackHost(url.host());
}

GURL IngestUrlForOrigin(const GURL& origin) {
  if (!origin.is_valid() || origin.has_username() || origin.has_password() ||
      origin.has_query() || origin.has_ref() ||
      (!origin.path().empty() && origin.path() != "/")) {
    return GURL();
  }
  GURL url = origin.GetWithEmptyPath().Resolve(kIngestPath);
  return IsAllowedIngestUrl(url) ? url : GURL();
}

}  // namespace cloud_chrome::analytics
