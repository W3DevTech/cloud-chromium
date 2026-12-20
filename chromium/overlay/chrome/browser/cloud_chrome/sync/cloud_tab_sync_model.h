// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SYNC_CLOUD_TAB_SYNC_MODEL_H_
#define CHROME_BROWSER_CLOUD_CHROME_SYNC_CLOUD_TAB_SYNC_MODEL_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/time/time.h"
#include "url/gurl.h"

namespace cloud_chrome::tab_sync {

// Plain data and rules for syncing local Spaces, their open tabs and the
// profile list with the CloudChromium account (design 04-account-sync,
// sections D and E). The wire format is the launcher's
// PUT|GET /api/sync/spaces and /api/sync/profiles
// (packages/launcher/src/sync.ts); this file keeps its limits in step.
//
// Nothing here touches the browser, the network or prefs, so a unit test pins
// every rule.

// Server limits (packages/launcher/src/sync.ts). A request over any of them is
// refused whole, so the client trims before it sends.
inline constexpr size_t kMaxSpaces = 64;
inline constexpr size_t kMaxTabsPerSpace = 200;
inline constexpr size_t kMaxPayloadBytes = 256 * 1024;
inline constexpr size_t kMaxUrlBytes = 4096;
inline constexpr size_t kMaxTitleBytes = 1024;
inline constexpr size_t kMaxNameBytes = 200;
inline constexpr size_t kMaxDeviceNameBytes = 100;
inline constexpr size_t kMaxProfiles = 100;
// Chromium has at most 56 default avatar icons (indexes 0..55, fewer on some
// platforms); a larger index crashes icon lookups, so none is stored.
inline constexpr int kMaxAvatarIndex = 55;

// How often the service uploads at most, and polls while a window is focused.
inline constexpr base::TimeDelta kUploadInterval = base::Seconds(30);
inline constexpr base::TimeDelta kPollInterval = base::Seconds(60);

// One tab as the browser knows it, before any filtering.
struct LocalTab {
  std::string title;
  GURL url;
  bool active = false;
};

// One local Space as the browser knows it, before any filtering.
struct LocalSpace {
  std::string space_id;
  std::string name;
  std::vector<LocalTab> tabs;
};

// What is stored and sent (the launcher's SyncedTab and SyncedSpace).
struct SyncedTab {
  std::string title;
  std::string url;
  bool active = false;

  bool operator==(const SyncedTab&) const = default;
};

struct SyncedSpace {
  std::string space_id;
  std::string name;
  std::vector<SyncedTab> tabs;

  bool operator==(const SyncedSpace&) const = default;
};

// Another install's snapshot (GET /api/sync/spaces).
struct DeviceSnapshot {
  std::string install_id;
  std::string device_name;
  base::Time updated_at;
  std::vector<SyncedSpace> spaces;

  bool operator==(const DeviceSnapshot&) const = default;
};

// True for a page worth syncing: http or https with a host, no embedded
// credentials and an address the server accepts. chrome://, file://,
// devtools://, about:, data:, blob:, view-source: and extension pages never
// sync (the server takes only http and https).
bool IsSyncableTabUrl(const GURL& url);

// `url` without its fragment, or nullopt when it is not syncable.
std::optional<std::string> SyncUrl(const GURL& url);

// Applies the filters and limits to the local Spaces:
//  - tabs that are not syncable are dropped, fragments are stripped;
//  - at most kMaxTabsPerSpace tabs per Space and kMaxSpaces Spaces;
//  - titles and names are cut to the server limits on a character boundary;
//  - when the encoded request would still pass kMaxPayloadBytes, tabs are
//    dropped from the end of the largest Space until it fits.
// Spaces keep their order. A Space with no syncable tab is still listed.
// `install_id` and `device_name` are only used to measure the payload.
std::vector<SyncedSpace> BuildSyncedSpaces(
    const std::vector<LocalSpace>& local_spaces,
    std::string_view install_id,
    std::string_view device_name);

// `device_name` cut to kMaxDeviceNameBytes; "This device" when empty.
std::string CleanDeviceName(std::string_view device_name);

// The body of PUT /api/sync/spaces.
std::string BuildSpacesUploadBody(std::string_view install_id,
                                  std::string_view device_name,
                                  const std::vector<SyncedSpace>& spaces);

// A stable fingerprint of what would be uploaded (the Spaces only: the install
// and device name do not change what other devices see of the tabs). Equal
// fingerprints mean nothing to upload.
std::string SpacesFingerprint(const std::vector<SyncedSpace>& spaces);

// Reads the body of GET /api/sync/spaces. nullopt when it is not the expected
// shape. Entries that are malformed or not syncable are skipped, so a bad row
// of another device never hides the rest.
std::optional<std::vector<DeviceSnapshot>> ParseDevicesResponse(
    std::string_view body);

// Decides when an upload is due: only when the content changed since the last
// successful upload, and at most once per interval (attempts count, so a
// failing server is not hammered).
class UploadChangeTracker {
 public:
  explicit UploadChangeTracker(base::TimeDelta min_interval = kUploadInterval);
  UploadChangeTracker(const UploadChangeTracker&);
  UploadChangeTracker& operator=(const UploadChangeTracker&);
  ~UploadChangeTracker();

  // True when `fingerprint` differs from the last uploaded one and at least
  // the minimum interval has passed since the last attempt.
  bool ShouldUpload(const std::string& fingerprint, base::TimeTicks now) const;
  // True when only the interval is holding a changed fingerprint back.
  bool ChangedButThrottled(const std::string& fingerprint,
                           base::TimeTicks now) const;
  void OnAttempt(base::TimeTicks now);
  void OnUploaded(const std::string& fingerprint);
  // True once an upload succeeded since the last Reset(): what the server holds
  // may then be stale, so a change to "nothing" must still be sent.
  bool has_uploaded() const { return last_uploaded_.has_value(); }
  // Forget everything (signed out, unlinked, switched off): the next upload is
  // unconditional.
  void Reset();

 private:
  base::TimeDelta min_interval_;
  std::optional<base::TimeTicks> last_attempt_;
  std::optional<std::string> last_uploaded_;
};

// --- Profiles (design section E) ---

// One profile of the account (the launcher's SyncedProfile / ProfileUpsert).
struct SyncedProfile {
  std::string profile_sync_id;
  std::string name;
  int avatar_index = 0;
  // The profile is deleted from the account: its sync data goes too. Only an
  // explicit "delete from my account" sets it.
  bool deleted = false;
  // The profile is not listed under "Profiles on your account", but its sync
  // data stays and keeps syncing. What turning "Show on my other devices" off
  // does (it is not a way to delete anything).
  bool hidden = false;

  bool operator==(const SyncedProfile&) const = default;
};

// True for the lowercase UUID form the server stores.
bool IsValidProfileSyncId(std::string_view id);
// A new random profile sync ID.
std::string NewProfileSyncId();

// Cuts the name to the server limit; "Profile" when empty. Drops entries with
// an invalid ID, entries beyond kMaxProfiles, and clamps the avatar index to
// the real icon range, 0..kMaxAvatarIndex.
std::vector<SyncedProfile> CleanProfiles(std::vector<SyncedProfile> profiles);

// The body of PUT /api/sync/profiles.
std::string BuildProfilesUploadBody(const std::vector<SyncedProfile>& profiles);
std::string ProfilesFingerprint(const std::vector<SyncedProfile>& profiles);
// Reads the body of GET /api/sync/profiles, tombstones included; callers
// decide what to show.
std::optional<std::vector<SyncedProfile>> ParseProfilesResponse(
    std::string_view body);

// The path of DELETE for one profile's data on the account, with the trailing
// slash the site needs (requests do not follow redirects), or the empty string
// when `profile_sync_id` is not a valid ID.
std::string BuildProfileDeletePath(std::string_view profile_sync_id);

// The IDs the account lists as deleted. Another device (or this one) ended
// those profiles' sync data, so no install may keep uploading to them.
std::vector<std::string> DeletedProfileIds(
    const std::vector<SyncedProfile>& profiles);

// Whether a response to the delete request means the data is gone: 200, or 404
// (the account holds no such profile, so there is nothing left to delete).
// Anything else (a refusal, a server error, no answer) is not.
bool IsProfileDeleteSuccess(int http_status);

}  // namespace cloud_chrome::tab_sync

#endif  // CHROME_BROWSER_CLOUD_CHROME_SYNC_CLOUD_TAB_SYNC_MODEL_H_
