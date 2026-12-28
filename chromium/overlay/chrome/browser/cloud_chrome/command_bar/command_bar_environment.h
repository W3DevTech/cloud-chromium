// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ENVIRONMENT_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ENVIRONMENT_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_cloud_tabs.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_move.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_suggestion_source.h"

namespace cloud_chrome::command_bar {

// Everything a CommandBarService needs to know about, or do to, the browser.
// One environment serves exactly one browser window. The production
// implementation (SpaceCommandBarEnvironment) reads SpaceRegistry, the native
// bindings and the lease registry; tests supply a fake. The service reads and
// acts only through this interface, so it holds no raw window, profile or
// registry pointers and cannot be handed targets by the page.
class CommandBarEnvironment {
 public:
  struct OpenTab {
    // Opaque to the service; the environment resolves it back to a tab.
    int32_t tab_id = 0;
    std::string title;
    std::string url;
    base::Time last_active;
    bool active = false;
    bool pinned = false;
    bool reusable = false;
  };

  // Presentation data only: a Space the sidebar already lists. It deliberately
  // carries no tabs and no lease state, so another Space's data cannot leak
  // through the default scope.
  struct SpaceInfo {
    std::string space_id;
    std::string display_name;
  };

  // One open tab of ANOTHER Space. Produced only for the All Spaces scope.
  struct OtherSpaceTab {
    std::string space_id;
    // Display name of that Space, for the Space badge.
    std::string space_name;
    // Opaque to the service; meaningful only together with `space_id`.
    int32_t tab_id = 0;
    std::string title;
    std::string url;
    base::Time last_active;
    bool same_profile = false;
    bool reusable = false;
  };

  // One open tab of another device on the same CloudChromium account, from the
  // last synced snapshot. Data only: the address is public-web (http/https,
  // no credentials, no fragment) and is opened by the service, never by the
  // page.
  struct RemoteDeviceTab {
    std::string device_name;
    std::string space_name;
    std::string title;
    std::string url;
  };

  virtual ~CommandBarEnvironment() = default;

  // The Space the window belongs to (canonical or same-profile child window),
  // or nullopt when the window is unregistered or gone. Evaluated fresh.
  virtual std::optional<std::string> GetCurrentSpaceId() const = 0;

  // Fresh facts for CommandBarLeasePolicy.
  virtual CommandBarLeaseFacts GetLeaseFacts() const = 0;
  // Fresh facts for ANOTHER Space `space_id`, read from the same registries
  // (binding and lease) the current window's facts come from. Used only to
  // gate activating that Space's tab in the All Spaces scope. `window_registered`
  // is false when the Space is no longer registered. Only the policy's verdict
  // ever reaches the page, never these facts.
  virtual CommandBarLeaseFacts GetLeaseFactsForSpace(
      std::string_view space_id) const = 0;

  // Open tabs of the CURRENT Space only: the canonical window plus its
  // same-profile child windows. Never another Space's tabs.
  virtual std::vector<OpenTab> ListOpenTabs() const = 0;
  // True while `tab_id` is still a tab of the current Space.
  virtual bool HasTab(int32_t tab_id) const = 0;
  // Activates the tab and its window. False when the tab is gone.
  virtual bool ActivateTab(int32_t tab_id) = 0;

  // All Spaces the sidebar lists, in stable order, including the current one.
  virtual std::vector<SpaceInfo> ListSpaces() const = 0;
  virtual bool HasSpace(std::string_view space_id) const = 0;
  // SpaceBrowserService::ActivateSpace. A human effect: it can create and show
  // a window in the target Space. Returns false when the request was not made
  // because there is no Space service or the Space is no longer registered.
  // True means only that the request was made: when the Space has no window,
  // SpaceBrowserService opens its profile and window asynchronously and
  // reports nothing back, so a failure there (EnsureProfile) is not observable
  // here and shows no error row.
  virtual bool ActivateSpace(std::string_view space_id) = 0;

  // Same predicate as IDC_CREATE_LOCAL_SPACE: not off-the-record and a Space
  // service exists.
  virtual bool CanCreateLocalSpace() const = 0;
  virtual void CreateLocalSpace() = 0;

  // Whether the All Spaces scope may be turned on for this window: false for
  // an unregistered or off-the-record window. Evaluated fresh.
  virtual bool CanListAllSpaces() const = 0;
  // Open tabs of every OTHER Space that currently has a window, never the
  // current Space's own tabs and never any Space's history. Called only while
  // the All Spaces scope is on for the open bar. Titles and URLs are read from
  // each Space's own windows and profile; nothing is copied between profiles.
  virtual std::vector<OtherSpaceTab> ListOtherSpaceTabs() const = 0;
  // True while `tab_id` is still a tab of the window of Space `space_id`, and
  // that Space is not the current one.
  virtual bool HasOtherSpaceTab(std::string_view space_id,
                                int32_t tab_id) const = 0;
  // Explicit selection of another Space's tab: SpaceBrowserService::
  // ActivateSpace for `space_id`, then activation of the tab inside that
  // Space's OWN window (re-resolved after ActivateSpace). It never moves,
  // reparents or inserts a WebContents across profiles. False when the Space
  // or tab is gone. A human effect, with the same documented consequences as
  // Switch to Space.
  virtual bool ActivateOtherSpaceTab(std::string_view space_id,
                                     int32_t tab_id) = 0;

  // The open tabs of the account's OTHER devices, from the last synced
  // snapshot, or empty when the browser is not signed in, this window's
  // profile has "Sync open tabs" off, or nothing was synced. Reads no network:
  // the snapshot is kept fresh by the sync service.
  virtual std::vector<RemoteDeviceTab> ListRemoteDeviceTabs() const = 0;

  // A fresh suggestion source for one show of the bar, bound to the window's
  // own profile (never another Space's), or null when suggestions are not
  // available. The caller destroys it when the bar closes.
  virtual std::unique_ptr<CommandBarSuggestionSource>
  CreateSuggestionSource() = 0;

  // A local Space and profile pair. Empty for unavailable destinations.
  virtual std::string RouteKey(std::string_view space_id) const = 0;
  virtual bool OpenRoute(std::string_view space_id, std::string_view key,
                         std::string_view url) = 0;

  // Opens `url` in a new foreground tab of the CURRENT Space's own window,
  // carrying `transition` (a ui::PageTransition value). The environment
  // resolves the window itself (never a last-active-browser lookup). False
  // when the window is no longer a Space window or the URL is refused; no tab
  // is created then. The caller has already applied the scheme allowlist and
  // the lease policy; the sink still refuses what it must never open:
  // anything but http(s), except an allowlisted chrome:// page
  // (IsAllowedTypedInternalUrl) and only when `typed_internal_page` says the
  // person typed exactly that address.
  virtual bool OpenUrlInNewTab(std::string_view url,
                               uint32_t transition,
                               bool typed_internal_page) = 0;

  // A fresh cloud tab source for one show of the bar, or null when cloud rows
  // are off (the second feature flag) so the bar produces no cloud rows and no
  // explanation. The caller destroys it when the bar closes.
  virtual std::unique_ptr<CloudTabSource> CreateCloudTabSource() = 0;

  // Whether activating a cloud row can open the cloud viewer. False in the
  // production environment until a deep-link path to the viewer exists; cloud
  // rows are then rendered disabled (CLOUD_VIEWER_UNAVAILABLE), not hidden.
  virtual bool CanOpenCloudViewer() const = 0;
  // The active tab of THIS window (the one the user is looking at when the bar
  // opens), or nullopt when the window is not a Space window, has no active
  // tab, or the tab does not belong to the Space's own profile. The URL is
  // empty when the page carries embedded credentials (such a tab is not
  // movable and its credentials are never copied). Evaluated fresh.
  virtual std::optional<OpenTab> GetCurrentTab() const = 0;

  // A fresh Move source for one show of the bar, or null when Move is off (the
  // cloud rows flag) so the bar produces no Move row and no explanation. The
  // caller stops and destroys it when the bar closes. Move never closes a tab
  // through the environment: the transfer closes the source tab after the
  // destination is ready, and the environment has no operation to do it.
  virtual std::unique_ptr<MoveTabSource> CreateMoveTabSource() = 0;

  // Opens (or focuses) the cloud viewer for `target` and returns. It sends no
  // input and waits for nothing: the viewer's own surface_ready and frame
  // handshake gates input. False when the viewer cannot be opened; no tab is
  // created then.
  virtual bool OpenCloudViewer(const CloudViewerTarget& target) = 0;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_ENVIRONMENT_H_
