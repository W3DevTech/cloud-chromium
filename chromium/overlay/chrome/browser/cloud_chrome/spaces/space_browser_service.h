// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_BROWSER_SERVICE_H_
#define CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_BROWSER_SERVICE_H_

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_controller.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "url/gurl.h"

class PrefRegistrySimple;

namespace os_crypt_async {
class Encryptor;
}  // namespace os_crypt_async

namespace content {
class JavaScriptDialogManager;
class WebContents;
}

namespace cloud_chrome::agent_control {
class AgentControlService;
class AgentNotices;
}  // namespace cloud_chrome::agent_control

namespace cloud_chrome::spaces {

class SpaceSidebarController;
class SpaceWindowSwitcher;
class SpaceProfileManager;

// Browser-process-owned Space state shared by all BrowserViews. Runtime
// bindings and authoritative leases are process-scoped; each BrowserView gets
// its own sidebar controller so selection and focus remain window-scoped.
class SpaceBrowserService {
 public:
  SpaceBrowserService();
  SpaceBrowserService(const SpaceBrowserService&) = delete;
  SpaceBrowserService& operator=(const SpaceBrowserService&) = delete;
  ~SpaceBrowserService();

  // Restore persisted profiles after browser thread registration and before
  // the first browser window opens.
  void InitializeProfiles();

  base::WeakPtr<SpaceBrowserService> GetWeakPtr();

  SpaceControlLeaseRegistry* control_leases() { return &control_leases_; }
  SpaceRegistry* registry() { return &registry_; }
  SpaceBrowserController* browser_controller() { return &browser_controller_; }

  // The agent control sessions of this process (the glow, the agent cursor and
  // the control bar of the windows an agent works in). Created on first use.
  agent_control::AgentControlService* agent_control();

  // What the person is told about local agents' Spaces. Created on first use.
  agent_control::AgentNotices* agent_notices();

  // Space layout (Labs -> Cloud browsing): one visible window per Space and
  // frame-matched swaps between Spaces of any profile. Created on first use.
  SpaceWindowSwitcher* window_switcher();

  // Whether `window`'s Space keeps rendering while hidden: it is paired with a
  // cloud Space, or an agent currently holds its control lease. Resolved from
  // the window's own Space (SP-05), never from its profile.
  bool ShouldKeepSpaceLive(BrowserWindowInterface* window) const;

  // Creates a controller whose registry and lease state are shared with the
  // browser process, while selection state is local to the caller/window.
  std::unique_ptr<SpaceSidebarController> CreateSidebarController();

  // Activates the already-bound browser window for a Space. This is a
  // presentation hook; it does not create, move, or rebind a Space.
  void ActivateSpace(std::string_view space_id);

  // Removes a persisted local Space and releases its profile lifetime hold.
  void RemoveLocalSpace(std::string_view space_id);

  // Creates a user-owned local Space, persists its stable identity, and opens
  // its isolated profile in a focused normal browser window.
  void CreateLocalSpace();

  struct NativeSpaceBinding {
    std::string local_space_id;
    std::string product_space_id;
    std::string profile_ref;
    std::string channel_token;
    std::string native_instance_id;
    uint64_t runtime_generation = 0;
    // A Space that a program on this computer drives (cloud_chrome/local_agent).
    // Never written to disk.
    bool local_agent = false;
  };

  // Gives `window`'s own Space to the local agent connection: a binding of its
  // own, without sign-in. False if the Space is already bound or has another
  // window as its main one. The signed-in path cannot pair such a Space.
  bool BindLocalAgentSpaceForWindow(BrowserWindowInterface* window,
                                    std::string channel_token);
  // Removes that binding and the Space's lease.
  void UnbindLocalAgentSpace(const std::string& local_space_id);
  bool IsLocalAgentSpace(const std::string& local_space_id) const;

  // Whether `window` belongs to an agent rather than the person: a Space a
  // local agent made that it controls now, or that the person has never had on
  // screen. Such a window is not shown by itself, is not where a link or a new
  // window of its profile goes, and is not published. Said by the local agent
  // service; without it no window is.
  using AgentOnlyCallback =
      base::RepeatingCallback<bool(BrowserWindowInterface*)>;
  void SetAgentOnlyCallback(AgentOnlyCallback callback);
  // Whether the window is an agent's Space, also after the person had it on
  // screen and the agent left: a page no one has used since the agent is still
  // the agent's (IsLeftInAgentSpace()).
  void SetAgentSpaceCallback(AgentOnlyCallback callback);

  // Something a page of an agent tried that the browser refused, by the reason
  // the running action is told. Does nothing for other tabs.
  // `main_navigation`: it was where the tab itself was going. `address`: what
  // the page wanted to open.
  using AgentRefusedCallback = base::RepeatingCallback<void(
      content::WebContents*, std::string_view, bool, const GURL&)>;
  void SetAgentRefusedCallback(AgentRefusedCallback callback);
  static void ReportAgentRefusal(content::WebContents* contents,
                                 std::string_view reason,
                                 bool main_navigation = false,
                                 const GURL& address = GURL());

  // Whether `contents` is a page of an agent for what it may put in front of
  // the person: held by one (IsAgentHeldContents()), in an agent's window that
  // is not on screen, or left by an agent and not used since
  // (IsLeftInAgentSpace()). Such a page opens tabs, never windows, raises
  // nothing and shows no chooser or sheet.
  static bool IsAgentsPage(content::WebContents* contents);
  // The most tabs a Space of an agent has.
  static constexpr int kMaxAgentTabs = 20;
  // Whether such a page may open a new tab. Says why not to the agent:
  // without a user gesture, or with kMaxAgentTabs there already.
  static bool MayAgentPageOpenTab(content::WebContents* contents,
                                  bool user_gesture,
                                  const GURL& address);
  // The `alert`, `confirm` and `prompt` of a page an agent works on are kept
  // for the agent. Null for every other tab.
  using AgentDialogsCallback =
      base::RepeatingCallback<content::JavaScriptDialogManager*(
          content::WebContents*)>;
  void SetAgentDialogsCallback(AgentDialogsCallback callback);
  static content::JavaScriptDialogManager* AgentDialogManager(
      content::WebContents* contents);
  // A tab of an agent's window is about to close itself, by script.
  using AgentTabClosingCallback =
      base::RepeatingCallback<void(content::WebContents*, bool by_script)>;
  void SetAgentTabClosingCallback(AgentTabClosingCallback callback);
  static void ReportAgentTabClosing(content::WebContents* contents,
                                    bool by_script);

  bool IsAgentOnly(BrowserWindowInterface* window) const;
  // Whether `contents` is a local agent's: in a Space whose lease an agent
  // holds, or in an agent's window the person has never had on screen
  // (IsAgentOnly()), whatever the lease says by now.
  bool IsHeldByLocalAgent(content::WebContents* contents) const;
  // The same two, for code outside Cloud Chromium. False without the service.
  static bool IsAgentOnlyWindow(BrowserWindowInterface* window);
  static bool IsAgentHeldContents(content::WebContents* contents);
  // Held now, or left by an agent and not used by the person since: what is
  // sent from such a tab is neither offered for saving nor kept as form data.
  // The page may answer after the agent has finished.
  static bool IsAgentsSubmission(content::WebContents* contents);
  // Whether the tab is in an agent's window (IsAgentOnly(), or one the tab was
  // left in) that is not on screen.
  static bool IsInUnseenAgentWindow(content::WebContents* contents);
  // Whether the tab is in an agent's Space and the person has not used the page
  // since the agent. A visit to the Space alone does not make its pages theirs.
  static bool IsLeftInAgentSpace(content::WebContents* contents);
  // SpaceWindowSwitcher::WasOpenedHidden(), likewise.
  static bool WasOpenedHiddenWindow(BrowserWindowInterface* window);

  // Pairs the browser window's already-registered local Space with an
  // account-authorized product Space. The local Space identity comes from the
  // browser-owned registry, never from renderer input.
  bool BindProductSpaceForWindow(BrowserWindowInterface* browser_window,
                                 std::string product_space_id,
                                 std::string channel_token,
                                 uint64_t runtime_generation);
  // Profile-level pairing: binds the first Space owned by `profile`. Prefer
  // BindProductSpaceForWindow when a window is at hand (SP-05: several Spaces
  // can share one profile).
  bool BindProductSpaceForProfile(Profile* profile,
                                  std::string product_space_id,
                                  std::string channel_token,
                                  uint64_t runtime_generation);
  SpaceControlLeaseRegistry::ApplyResult ApplyProductControlLease(
      Profile* profile,
      std::string_view product_space_id,
      std::string_view holder,
      std::string principal_id,
      uint64_t epoch,
      base::Time expires_at,
      uint64_t runtime_generation);
  // Clears the lease of the profile's paired Space. Kept for profile-level
  // callers; the Space-scoped ClearProductControlLeaseForLocalSpace is what
  // per-window pairing uses.
  void ClearProductControlLease(Profile* profile);
  // Clears the control lease of exactly one local Space (SP-05: another Space
  // window of the same profile keeps its own lease).
  void ClearProductControlLeaseForLocalSpace(std::string_view local_space_id);
  std::optional<std::string> GetLocalSpaceForProfile(Profile* profile) const;
  // The Space that `window` owns, whatever its kind (SP-05: per window). This
  // is the Space identity the command bar, the status page and keep-live use.
  std::optional<std::string> GetSpaceForWindow(
      BrowserWindowInterface* browser_window) const;
  // The Space that `browser_window` owns when it is a persisted local Space
  // (an isolated `local-` profile with a catalog entry). Window-scoped Spaces
  // do not qualify.
  std::optional<std::string> GetLocalSpaceForWindow(
      BrowserWindowInterface* browser_window) const;
  // Window resolution for WebUI callers (the chrome://cloud-chrome-remote
  // pairing page), which only hold a WebContents.
  BrowserWindowInterface* GetWindowForWebContents(
      content::WebContents* contents) const;
  // The Space that owns the window hosting `contents`, whatever its kind
  // (`local-` or window-scoped). The remote pairing page uses this so a
  // window-scoped Space (SP-05) can pair and reattach from the UI, not only the
  // profile's durable local Space.
  std::optional<std::string> GetSpaceForWebContents(
      content::WebContents* contents) const;
  std::optional<NativeSpaceBinding> GetNativeSpaceBinding(
      std::string_view local_space_id) const;
  const std::string& native_instance_id() const { return native_instance_id_; }
  bool ClaimNativeCommandConsumer(std::string_view local_space_id,
                                  std::string consumer_id);
  void ReleaseNativeCommandConsumer(std::string_view local_space_id,
                                    std::string_view consumer_id);

  // Registers the durable local catalog before BrowserViews are constructed.
  static void RegisterLocalStatePrefs(PrefRegistrySimple* registry);

 private:
  SpaceControlLeaseRegistry control_leases_;
  SpaceRegistry registry_;
  SpaceBrowserController browser_controller_;
  const std::string native_instance_id_;
  std::unique_ptr<SpaceProfileManager> profile_manager_;
  std::unique_ptr<SpaceWindowSwitcher> window_switcher_;
  std::unique_ptr<agent_control::AgentControlService> agent_control_;
  std::unique_ptr<agent_control::AgentNotices> agent_notices_;
  base::CallbackListSubscription notices_subscription_;
  std::map<std::string, std::string, std::less<>> native_command_consumers_;
  std::map<std::string, std::unique_ptr<ScopedProfileKeepAlive>, std::less<>>
      local_space_keep_alives_;
  std::vector<std::pair<std::string, std::string>> local_spaces_;
  std::map<std::string, NativeSpaceBinding, std::less<>> native_bindings_;
  AgentOnlyCallback agent_only_;
  AgentOnlyCallback agent_space_;
  AgentRefusedCallback agent_refused_;
  AgentDialogsCallback agent_dialogs_;
  AgentTabClosingCallback agent_tab_closing_;
  // Channel tokens are stored OSCrypt-encrypted in Local State. Entries read
  // before OSCrypt was ready wait here.
  scoped_refptr<os_crypt_async::Encryptor> encryptor_;
  std::vector<base::DictValue> pending_encrypted_bindings_;
  size_t next_local_space_number_ = 1;
  // SP-05: ids the registry knew at the last change notification. A
  // window-scoped Space that leaves the registry (its window closed) is pruned
  // from native_bindings_/native_command_consumers_ here so a dead window's
  // cloud binding is neither kept nor persisted.
  std::vector<std::string> registry_space_snapshot_;
  base::CallbackListSubscription registry_changed_subscription_;
  // Declared last so it is released before `control_leases_`.
  base::CallbackListSubscription keep_live_lease_subscription_;

  void LoadLocalSpaces();
  void LoadNativeSpaceBindings();
  void OnEncryptor(scoped_refptr<os_crypt_async::Encryptor> encryptor);
  void AddLoadedNativeBinding(const base::DictValue& entry,
                              const std::string& channel_token);
  void PersistLocalSpaces();
  void PersistNativeSpaceBindings();
  void RestoreLocalSpaceProfiles();
  bool KeepLocalSpaceProfileAlive(std::string_view space_id, Profile* profile);
  std::string GetLocalSpaceName(std::string_view space_id) const;
  // Space names in Local State, by Space id.
  std::u16string LoadSpaceName(BrowserWindowInterface* window) const;
  void SaveSpaceName(BrowserWindowInterface* window,
                     const std::u16string& name);
  void SaveLastSpace(BrowserWindowInterface* window);
  // Prunes bindings for window-scoped Spaces the registry dropped.
  void OnRegistryChanged();

  base::WeakPtrFactory<SpaceBrowserService> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::spaces

#endif  // CHROME_BROWSER_CLOUD_CHROME_SPACES_SPACE_BROWSER_SERVICE_H_
