// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_model.h"

#include <algorithm>
#include <utility>

#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/uuid.h"
#include "base/values.h"

namespace cloud_chrome::tab_sync {

namespace {

// Headroom under the server's byte limit for what the estimate may miss.
constexpr size_t kPayloadSlackBytes = 512;

std::string Truncated(std::string_view text, size_t max_bytes) {
  std::string out;
  base::TruncateUTF8ToByteSize(std::string(text), max_bytes, &out);
  return out;
}

// "2026-12-18T10:00:00.000Z" (what the server writes), or a null time.
base::Time ParseIsoTime(const std::string& text) {
  if (text.size() < 20 || text[4] != '-' || text[7] != '-' ||
      text[10] != 'T' || text[13] != ':' || text[16] != ':') {
    return base::Time();
  }
  base::Time::Exploded exploded = {};
  if (!base::StringToInt(text.substr(0, 4), &exploded.year) ||
      !base::StringToInt(text.substr(5, 2), &exploded.month) ||
      !base::StringToInt(text.substr(8, 2), &exploded.day_of_month) ||
      !base::StringToInt(text.substr(11, 2), &exploded.hour) ||
      !base::StringToInt(text.substr(14, 2), &exploded.minute) ||
      !base::StringToInt(text.substr(17, 2), &exploded.second)) {
    return base::Time();
  }
  base::Time time;
  return base::Time::FromUTCExploded(exploded, &time) ? time : base::Time();
}

std::string ToJson(const base::DictValue& dict) {
  std::string json;
  base::JSONWriter::Write(dict, &json);
  return json;
}

base::DictValue TabToValue(const SyncedTab& tab) {
  base::DictValue value;
  value.Set("title", tab.title);
  value.Set("url", tab.url);
  value.Set("active", tab.active);
  return value;
}

base::ListValue SpacesToValue(const std::vector<SyncedSpace>& spaces) {
  base::ListValue list;
  for (const SyncedSpace& space : spaces) {
    base::DictValue entry;
    entry.Set("spaceId", space.space_id);
    entry.Set("name", space.name);
    base::ListValue tabs;
    for (const SyncedTab& tab : space.tabs) {
      tabs.Append(TabToValue(tab));
    }
    entry.Set("tabs", std::move(tabs));
    list.Append(std::move(entry));
  }
  return list;
}

std::string JsonOfList(base::ListValue list) {
  std::string json;
  base::JSONWriter::Write(base::Value(std::move(list)), &json);
  return json;
}

size_t TabBytes(const SyncedTab& tab) {
  std::string json;
  base::JSONWriter::Write(TabToValue(tab), &json);
  return json.size() + 1;  // The comma.
}

}  // namespace

bool IsSyncableTabUrl(const GURL& url) {
  return url.is_valid() && url.SchemeIsHTTPOrHTTPS() && url.has_host() &&
         !url.has_username() && !url.has_password();
}

std::optional<std::string> SyncUrl(const GURL& url) {
  if (!IsSyncableTabUrl(url)) {
    return std::nullopt;
  }
  GURL::Replacements replacements;
  replacements.ClearRef();
  const GURL stripped = url.ReplaceComponents(replacements);
  if (!stripped.is_valid() || stripped.spec().size() > kMaxUrlBytes) {
    return std::nullopt;
  }
  return stripped.spec();
}

std::string CleanDeviceName(std::string_view device_name) {
  std::string name(base::TrimWhitespaceASCII(device_name, base::TRIM_ALL));
  if (name.empty()) {
    return "This device";
  }
  return Truncated(name, kMaxDeviceNameBytes);
}

std::vector<SyncedSpace> BuildSyncedSpaces(
    const std::vector<LocalSpace>& local_spaces,
    std::string_view install_id,
    std::string_view device_name) {
  std::vector<SyncedSpace> spaces;
  for (const LocalSpace& local : local_spaces) {
    if (spaces.size() >= kMaxSpaces) {
      break;
    }
    if (local.space_id.empty() || local.space_id.size() > 128) {
      continue;
    }
    SyncedSpace space;
    space.space_id = local.space_id;
    space.name = Truncated(local.name, kMaxNameBytes);
    for (const LocalTab& tab : local.tabs) {
      if (space.tabs.size() >= kMaxTabsPerSpace) {
        break;
      }
      std::optional<std::string> url = SyncUrl(tab.url);
      if (!url) {
        continue;
      }
      space.tabs.push_back(SyncedTab{.title = Truncated(tab.title, kMaxTitleBytes),
                                     .url = std::move(*url),
                                     .active = tab.active});
    }
    spaces.push_back(std::move(space));
  }

  // Fit the request under the server's byte limit.
  std::string base_body = BuildSpacesUploadBody(
      install_id, CleanDeviceName(device_name), [&] {
        std::vector<SyncedSpace> shells;
        for (const SyncedSpace& space : spaces) {
          shells.push_back(
              SyncedSpace{.space_id = space.space_id, .name = space.name});
        }
        return shells;
      }());
  size_t total = base_body.size() + kPayloadSlackBytes;
  for (const SyncedSpace& space : spaces) {
    for (const SyncedTab& tab : space.tabs) {
      total += TabBytes(tab);
    }
  }
  while (total > kMaxPayloadBytes) {
    SyncedSpace* largest = nullptr;
    for (SyncedSpace& space : spaces) {
      if (!space.tabs.empty() &&
          (!largest || space.tabs.size() > largest->tabs.size())) {
        largest = &space;
      }
    }
    if (!largest) {
      break;
    }
    total -= TabBytes(largest->tabs.back());
    largest->tabs.pop_back();
  }
  return spaces;
}

std::string BuildSpacesUploadBody(std::string_view install_id,
                                  std::string_view device_name,
                                  const std::vector<SyncedSpace>& spaces) {
  base::DictValue body;
  body.Set("installId", std::string(install_id));
  body.Set("deviceName", CleanDeviceName(device_name));
  body.Set("spaces", SpacesToValue(spaces));
  return ToJson(body);
}

std::string SpacesFingerprint(const std::vector<SyncedSpace>& spaces) {
  return JsonOfList(SpacesToValue(spaces));
}

std::optional<std::vector<DeviceSnapshot>> ParseDevicesResponse(
    std::string_view body) {
  std::optional<base::Value> parsed =
      base::JSONReader::Read(body, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return std::nullopt;
  }
  const base::ListValue* devices = parsed->GetDict().FindList("devices");
  if (!devices) {
    return std::nullopt;
  }
  std::vector<DeviceSnapshot> result;
  for (const base::Value& device_value : *devices) {
    const base::DictValue* device = device_value.GetIfDict();
    if (!device) {
      continue;
    }
    const std::string* install_id = device->FindString("installId");
    const std::string* device_name = device->FindString("deviceName");
    const base::ListValue* spaces = device->FindList("spaces");
    if (!install_id || install_id->empty() || !device_name || !spaces) {
      continue;
    }
    DeviceSnapshot snapshot;
    snapshot.install_id = *install_id;
    snapshot.device_name = CleanDeviceName(*device_name);
    if (const std::string* updated = device->FindString("updatedAt")) {
      snapshot.updated_at = ParseIsoTime(*updated);
    }
    for (const base::Value& space_value : *spaces) {
      const base::DictValue* space = space_value.GetIfDict();
      if (!space) {
        continue;
      }
      const std::string* space_id = space->FindString("spaceId");
      const std::string* name = space->FindString("name");
      const base::ListValue* tabs = space->FindList("tabs");
      if (!space_id || space_id->empty() || !tabs) {
        continue;
      }
      SyncedSpace synced;
      synced.space_id = *space_id;
      synced.name = name ? Truncated(*name, kMaxNameBytes) : std::string();
      for (const base::Value& tab_value : *tabs) {
        const base::DictValue* tab = tab_value.GetIfDict();
        if (!tab || synced.tabs.size() >= kMaxTabsPerSpace) {
          continue;
        }
        const std::string* url = tab->FindString("url");
        const std::string* title = tab->FindString("title");
        if (!url) {
          continue;
        }
        // A row of another device is data, not an instruction: only syncable
        // addresses are kept, whatever the server held.
        std::optional<std::string> clean = SyncUrl(GURL(*url));
        if (!clean) {
          continue;
        }
        synced.tabs.push_back(SyncedTab{
            .title = title ? Truncated(*title, kMaxTitleBytes) : std::string(),
            .url = std::move(*clean),
            .active = tab->FindBool("active").value_or(false)});
      }
      snapshot.spaces.push_back(std::move(synced));
      if (snapshot.spaces.size() >= kMaxSpaces) {
        break;
      }
    }
    result.push_back(std::move(snapshot));
  }
  return result;
}

// --- UploadChangeTracker ---

UploadChangeTracker::UploadChangeTracker(base::TimeDelta min_interval)
    : min_interval_(min_interval) {}

UploadChangeTracker::UploadChangeTracker(const UploadChangeTracker&) = default;
UploadChangeTracker& UploadChangeTracker::operator=(
    const UploadChangeTracker&) = default;
UploadChangeTracker::~UploadChangeTracker() = default;

bool UploadChangeTracker::ShouldUpload(const std::string& fingerprint,
                                       base::TimeTicks now) const {
  if (last_uploaded_ && *last_uploaded_ == fingerprint) {
    return false;
  }
  return !last_attempt_ || now - *last_attempt_ >= min_interval_;
}

bool UploadChangeTracker::ChangedButThrottled(const std::string& fingerprint,
                                              base::TimeTicks now) const {
  const bool changed = !last_uploaded_ || *last_uploaded_ != fingerprint;
  return changed && !ShouldUpload(fingerprint, now);
}

void UploadChangeTracker::OnAttempt(base::TimeTicks now) {
  last_attempt_ = now;
}

void UploadChangeTracker::OnUploaded(const std::string& fingerprint) {
  last_uploaded_ = fingerprint;
}

void UploadChangeTracker::Reset() {
  last_attempt_.reset();
  last_uploaded_.reset();
}

// --- Profiles ---

bool IsValidProfileSyncId(std::string_view id) {
  const base::Uuid uuid = base::Uuid::ParseLowercase(id);
  return uuid.is_valid();
}

std::string NewProfileSyncId() {
  return base::Uuid::GenerateRandomV4().AsLowercaseString();
}

std::vector<SyncedProfile> CleanProfiles(std::vector<SyncedProfile> profiles) {
  std::vector<SyncedProfile> result;
  for (SyncedProfile& profile : profiles) {
    if (result.size() >= kMaxProfiles) {
      break;
    }
    if (!IsValidProfileSyncId(profile.profile_sync_id)) {
      continue;
    }
    const bool duplicate = std::any_of(
        result.begin(), result.end(), [&](const SyncedProfile& other) {
          return other.profile_sync_id == profile.profile_sync_id;
        });
    if (duplicate) {
      continue;
    }
    std::string name(base::TrimWhitespaceASCII(profile.name, base::TRIM_ALL));
    profile.name = name.empty() ? "Profile" : Truncated(name, kMaxNameBytes);
    profile.avatar_index =
        std::clamp(profile.avatar_index, 0, kMaxAvatarIndex);
    result.push_back(std::move(profile));
  }
  return result;
}

namespace {

base::ListValue ProfilesToValue(const std::vector<SyncedProfile>& profiles) {
  base::ListValue list;
  for (const SyncedProfile& profile : profiles) {
    base::DictValue entry;
    entry.Set("profileSyncId", profile.profile_sync_id);
    entry.Set("name", profile.name);
    entry.Set("avatarIndex", profile.avatar_index);
    entry.Set("deleted", profile.deleted);
    entry.Set("hidden", profile.hidden);
    list.Append(std::move(entry));
  }
  return list;
}

}  // namespace

std::string BuildProfilesUploadBody(
    const std::vector<SyncedProfile>& profiles) {
  base::DictValue body;
  body.Set("profiles", ProfilesToValue(profiles));
  return ToJson(body);
}

std::string ProfilesFingerprint(const std::vector<SyncedProfile>& profiles) {
  return JsonOfList(ProfilesToValue(profiles));
}

std::optional<std::vector<SyncedProfile>> ParseProfilesResponse(
    std::string_view body) {
  std::optional<base::Value> parsed =
      base::JSONReader::Read(body, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return std::nullopt;
  }
  const base::ListValue* list = parsed->GetDict().FindList("profiles");
  if (!list) {
    return std::nullopt;
  }
  std::vector<SyncedProfile> result;
  for (const base::Value& value : *list) {
    const base::DictValue* entry = value.GetIfDict();
    if (!entry) {
      continue;
    }
    const std::string* id = entry->FindString("profileSyncId");
    const std::string* name = entry->FindString("name");
    if (!id || !IsValidProfileSyncId(*id) || !name) {
      continue;
    }
    result.push_back(SyncedProfile{
        .profile_sync_id = *id,
        .name = Truncated(*name, kMaxNameBytes),
        .avatar_index = std::clamp(entry->FindInt("avatarIndex").value_or(0),
                                   0, kMaxAvatarIndex),
        .deleted = entry->FindBool("deleted").value_or(false),
        .hidden = entry->FindBool("hidden").value_or(false)});
  }
  return result;
}

std::string BuildProfileDeletePath(std::string_view profile_sync_id) {
  if (!IsValidProfileSyncId(profile_sync_id)) {
    return std::string();
  }
  return base::StrCat({"/api/sync/profiles/", profile_sync_id, "/"});
}

std::vector<std::string> DeletedProfileIds(
    const std::vector<SyncedProfile>& profiles) {
  std::vector<std::string> result;
  for (const SyncedProfile& profile : profiles) {
    if (profile.deleted && IsValidProfileSyncId(profile.profile_sync_id)) {
      result.push_back(profile.profile_sync_id);
    }
  }
  return result;
}

bool IsProfileDeleteSuccess(int http_status) {
  return http_status == 200 || http_status == 404;
}

}  // namespace cloud_chrome::tab_sync
