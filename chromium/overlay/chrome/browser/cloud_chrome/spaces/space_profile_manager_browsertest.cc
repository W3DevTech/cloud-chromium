// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/common/chrome_switches.h"
#include "base/command_line.h"
#include "chrome/browser/cloud_chrome/spaces/space_profile_manager.h"

#include <optional>
#include <string>
#include <utility>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/test_future.h"
#include "base/threading/thread_restrictions.h"
#include "build/build_config.h"
#include "chrome/browser/browser_features.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_controller.h"
#include "chrome/browser/cloud_chrome/spaces/space_control_lease.h"
#include "chrome/browser/cloud_chrome/spaces/space_input_gate.h"
#if BUILDFLAG(IS_LINUX)
#include "chrome/browser/cloud_chrome/spaces/space_input_event_handler.h"
#endif
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/profiles/delete_profile_helper.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_metrics.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/interactive_test_utils.h"
#include "chrome/test/base/profile_destruction_waiter.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/window_open_disposition.h"
#include "ui/base/base_window.h"

namespace cloud_chrome::spaces {

namespace {

constexpr char kPersistencePage[] = "/title1.html";
constexpr char kPersistenceWorker[] = "/space-persistence-worker.js";
constexpr char kPersistencePortFile[] = "CloudSpaceStorageTestPort";

base::FilePath PersistencePortPath() {
  return g_browser_process->profile_manager()->user_data_dir().AppendASCII(
      kPersistencePortFile);
}

std::unique_ptr<net::test_server::HttpResponse> HandlePersistenceWorker(
    const net::test_server::HttpRequest& request) {
  if (request.relative_url != kPersistenceWorker) {
    return nullptr;
  }

  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_content_type("text/javascript");
  response->set_content(R"(
    self.addEventListener('install', event => {
      event.waitUntil(
        caches.open('space-worker-cache').then(cache =>
          cache.put('/space-worker-marker', new Response('worker-state'))
        ).then(() => self.skipWaiting())
      );
    });
    self.addEventListener('activate', event => {
      event.waitUntil(self.clients.claim());
    });
  )");
  return response;
}

void ConfigurePersistenceServer(net::test_server::EmbeddedTestServer* server,
                                const base::FilePath& test_data_dir) {
  server->RegisterRequestHandler(base::BindRepeating(&HandlePersistenceWorker));
  server->AddDefaultHandlers(test_data_dir);
}

std::string PersistenceSetupScript(const std::string& value) {
  std::string script = R"(
    (async () => {
      const value = VALUE;
      document.cookie = `space-cookie=${value}; Max-Age=3600; Path=/`;
      localStorage.setItem('space-local-storage', value);

      const database = await new Promise((resolve, reject) => {
        const request = indexedDB.open('space-persistence-db', 1);
        request.onupgradeneeded = () =>
            request.result.createObjectStore('values');
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
      });
      await new Promise((resolve, reject) => {
        const transaction = database.transaction('values', 'readwrite');
        transaction.objectStore('values').put(value, 'marker');
        transaction.oncomplete = resolve;
        transaction.onerror = () => reject(transaction.error);
      });
      database.close();

      const pageCache = await caches.open('space-page-cache');
      await pageCache.put('/space-page-marker', new Response(value));

      const registration = await navigator.serviceWorker.register(
          '/space-persistence-worker.js');
      await navigator.serviceWorker.ready;
      const workerCache = await caches.open('space-worker-cache');
      const workerMarker = await workerCache.match('/space-worker-marker');

      return JSON.stringify({
        cookie: document.cookie,
        localStorage: localStorage.getItem('space-local-storage'),
        indexedDb: value,
        pageCache: await (await pageCache.match('/space-page-marker')).text(),
        serviceWorker: registration.active && workerMarker
            ? await workerMarker.text()
            : 'missing',
      });
    })()
  )";
  base::ReplaceSubstringsAfterOffset(&script, 0, "VALUE", "'" + value + "'");
  return script;
}

constexpr char kPersistenceReadScript[] = R"(
  (async () => {
    const database = await new Promise((resolve, reject) => {
      const request = indexedDB.open('space-persistence-db', 1);
      request.onsuccess = () => resolve(request.result);
      request.onerror = () => reject(request.error);
    });
    const indexed_db_value = await new Promise((resolve, reject) => {
      const transaction = database.transaction('values', 'readonly');
      const request = transaction.objectStore('values').get('marker');
      request.onsuccess = () => resolve(request.result);
      request.onerror = () => reject(request.error);
    });
    database.close();

    const pageCache = await caches.open('space-page-cache');
    const pageMarker = await pageCache.match('/space-page-marker');
    const registration = await navigator.serviceWorker.getRegistration('/');
    const workerCache = await caches.open('space-worker-cache');
    const workerMarker = await workerCache.match('/space-worker-marker');

    return JSON.stringify({
      cookie: document.cookie,
      localStorage: localStorage.getItem('space-local-storage'),
      indexedDb: indexed_db_value,
      pageCache: pageMarker ? await pageMarker.text() : 'missing',
      serviceWorker: registration && registration.active && workerMarker
          ? await workerMarker.text()
          : 'missing',
    });
  })()
)";

std::string ExpectedPersistenceState(const std::string& value) {
  return "{\"cookie\":\"space-cookie=" + value + "\",\"localStorage\":\"" +
         value + "\",\"indexedDb\":\"" + value + "\",\"pageCache\":\"" + value +
         "\",\"serviceWorker\":\"worker-state\"}";
}

content::WebContents* WaitForActiveWebContents(
    BrowserWindowInterface* browser_window) {
  if (content::WebContents* contents =
          browser_window->GetTabStripModel()->GetActiveWebContents()) {
    return contents;
  }

  base::test::TestFuture<BrowserWindowInterface*> active_tab_future;
  auto subscription = browser_window->RegisterActiveTabDidChange(
      active_tab_future.GetRepeatingCallback());
  browser_window->OpenGURL(GURL("about:blank"),
                           WindowOpenDisposition::NEW_FOREGROUND_TAB);
  if (!active_tab_future.Wait()) {
    return nullptr;
  }
  return browser_window->GetTabStripModel()->GetActiveWebContents();
}

}  // namespace

class SpaceProfileManagerBrowserTest : public InProcessBrowserTest {
 public:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }
  SpaceProfileManagerBrowserTest() {
    feature_list_.InitAndEnableFeature(features::kDestroyProfileOnBrowserClose);
  }

 private:
  base::test::ScopedFeatureList feature_list_;
};

IN_PROC_BROWSER_TEST_F(SpaceProfileManagerBrowserTest,
                       AllocatesStableIsolatedSpaceProfilesAndWindows) {
  SpaceProfileManager profile_manager(g_browser_process->profile_manager());

  base::test::TestFuture<Profile*> alpha_future;
  profile_manager.EnsureProfile("space-alpha", alpha_future.GetCallback());
  Profile* alpha = alpha_future.Get();
  ASSERT_NE(alpha, nullptr);

  base::test::TestFuture<Profile*> alpha_again_future;
  profile_manager.EnsureProfile("space-alpha",
                                alpha_again_future.GetCallback());
  EXPECT_EQ(alpha, alpha_again_future.Get());
  EXPECT_EQ(alpha, profile_manager.GetLoadedProfile("space-alpha"));
  EXPECT_EQ(alpha->GetPath(),
            profile_manager.ProfilePathForSpace("space-alpha"));

  base::test::TestFuture<Profile*> beta_future;
  profile_manager.EnsureProfile("space-beta", beta_future.GetCallback());
  Profile* beta = beta_future.Get();
  ASSERT_NE(beta, nullptr);
  EXPECT_NE(alpha, beta);
  EXPECT_NE(alpha->GetPath(), beta->GetPath());

  const base::Time lease_now = base::Time::Now();
  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  EXPECT_EQ(SpaceRegistry::BindResult::kBound,
            registry.BindProfile("space-alpha", alpha));
  EXPECT_EQ(SpaceRegistry::BindResult::kBound,
            registry.BindProfile("space-alpha", alpha));
  // SP-05: a profile can own several Spaces (one window per Space).
  EXPECT_EQ(SpaceRegistry::BindResult::kBound,
            registry.BindProfile("space-other", alpha));
  EXPECT_EQ(SpaceRegistry::BindResult::kBound,
            registry.BindProfile("space-beta", beta));
  EXPECT_EQ((std::vector<std::string>{"space-alpha", "space-other"}),
            registry.GetSpaceIdsForProfile(alpha));
  EXPECT_EQ((std::vector<std::string>{"space-beta"}),
            registry.GetSpaceIdsForProfile(beta));
  // The profile-level lookup stays the first Space in id order.
  EXPECT_EQ(std::optional<std::string>("space-alpha"),
            registry.GetSpaceForProfile(alpha));

  SpaceBrowserController browser_controller(&registry);
  base::test::TestFuture<BrowserWindowInterface*> alpha_window_future;
  browser_controller.CreateWindowForSpace("space-alpha", alpha,
                                          alpha_window_future.GetCallback());
  BrowserWindowInterface* alpha_window = alpha_window_future.Get();
  ASSERT_NE(alpha_window, nullptr);
  EXPECT_EQ(alpha, alpha_window->GetProfile());
  EXPECT_EQ(alpha_window, registry.GetBrowserWindow("space-alpha"));

  base::test::TestFuture<BrowserWindowInterface*> beta_window_future;
  browser_controller.CreateWindowForSpace("space-beta", beta,
                                          beta_window_future.GetCallback());
  BrowserWindowInterface* beta_window = beta_window_future.Get();
  ASSERT_NE(beta_window, nullptr);
  EXPECT_EQ(beta, beta_window->GetProfile());
  EXPECT_NE(alpha_window, beta_window);
  EXPECT_EQ(beta_window, registry.GetBrowserWindow("space-beta"));
  EXPECT_EQ(SpaceRegistry::BindResult::kWindowAlreadyBound,
            registry.BindBrowserWindow("space-beta", alpha_window));

  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-alpha",
                .holder = SpaceControlLeaseRegistry::Holder::kHuman,
                .principal_id = "human-alpha",
                .epoch = 1,
                .expires_at = lease_now + base::Minutes(5),
                .runtime_generation = 7,
            }));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-beta",
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "agent-beta",
                .epoch = 1,
                .expires_at = lease_now + base::Minutes(5),
                .runtime_generation = 7,
            }));

  EXPECT_EQ(std::optional<std::string>("space-alpha"),
            registry.GetSpaceForBrowserWindow(alpha_window));
  EXPECT_EQ(std::optional<std::string>("space-beta"),
            registry.GetSpaceForBrowserWindow(beta_window));

  SpaceInputGate input_gate(&registry, &leases);
  EXPECT_EQ(SpaceInputGate::Decision::kAllowed,
            input_gate.CheckHumanInput(alpha_window));
  EXPECT_EQ(SpaceInputGate::Decision::kAllowed,
            input_gate.CheckAgentInput(beta_window, "agent-beta", 1, 7));
  EXPECT_EQ(SpaceInputGate::Decision::kAgentOwnsSpace,
            input_gate.CheckHumanInput(beta_window));
  EXPECT_EQ(SpaceInputGate::Decision::kNotAgentOwner,
            input_gate.CheckAgentInput(alpha_window, "human-alpha", 1, 7));
  EXPECT_EQ(SpaceInputGate::Decision::kNotAuthorized,
            input_gate.CheckAgentInput(beta_window, "other-agent", 1, 7));

  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-beta",
                .holder = SpaceControlLeaseRegistry::Holder::kHuman,
                .principal_id = "human-beta",
                .epoch = 2,
                .expires_at = lease_now + base::Minutes(5),
                .runtime_generation = 7,
            }));
  EXPECT_EQ(SpaceInputGate::Decision::kLeaseStale,
            input_gate.CheckAgentInput(beta_window, "agent-beta", 1, 7));
  EXPECT_EQ(SpaceInputGate::Decision::kAllowed,
            input_gate.CheckHumanInput(beta_window));

  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-beta",
                .holder = SpaceControlLeaseRegistry::Holder::kUnowned,
                .principal_id = "",
                .epoch = 3,
                .expires_at = lease_now + base::Minutes(5),
                .runtime_generation = 7,
            }));
  EXPECT_EQ(SpaceInputGate::Decision::kNoLease,
            input_gate.CheckHumanInput(beta_window));

  const auto profile_shutdown_lease = SpaceControlLeaseRegistry::Lease{
      .space_id = "space-beta",
      .holder = SpaceControlLeaseRegistry::Holder::kAgent,
      .principal_id = "agent-beta",
      .epoch = 4,
      .expires_at = lease_now + base::Minutes(5),
      .runtime_generation = 7,
  };
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(profile_shutdown_lease));
  registry.OnProfileWillBeDestroyed(beta);
  EXPECT_FALSE(leases.GetLease("space-beta"));
  EXPECT_EQ(nullptr, registry.GetBrowserWindow("space-beta"));
  EXPECT_EQ(SpaceInputGate::Decision::kUnknownWindow,
            input_gate.CheckHumanInput(beta_window));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kStaleEpoch,
            leases.ApplyAuthoritativeLease(profile_shutdown_lease));
}

IN_PROC_BROWSER_TEST_F(
    SpaceProfileManagerBrowserTest,
    AdoptsPreexistingWindowAndScopesLaterWindowsToTheirOwnSpaces) {
  SpaceProfileManager profile_manager(g_browser_process->profile_manager());
  auto ensure_profile = [&profile_manager](const std::string& space_id) {
    base::test::TestFuture<Profile*> future;
    profile_manager.EnsureProfile(space_id, future.GetCallback());
    return future.Get();
  };

  Profile* profile_a = ensure_profile("space-child-a");
  Profile* profile_b = ensure_profile("space-child-b");
  Profile* unbound_profile = ensure_profile("space-child-unbound");
  ASSERT_NE(profile_a, nullptr);
  ASSERT_NE(profile_b, nullptr);
  ASSERT_NE(unbound_profile, nullptr);

  auto create_window = [this](Profile* profile) {
    base::test::TestFuture<BrowserWindowInterface*> future;
    BrowserWindowCreateParams params(*profile, /*from_user_gesture=*/false);
    params.should_trigger_session_restore = false;
    CreateBrowserWindow(std::move(params), future.GetCallback());
    BrowserWindowInterface* window = future.Get();
    if (window) {
      AddBlankTabAndShow(window);
    }
    return window;
  };
  // This same-profile browser exists before the Space is bound. Binding the
  // profile must adopt it as a child but leave room for the controller's
  // explicit canonical window.
  BrowserWindowInterface* preexisting_a = create_window(profile_a);
  ASSERT_NE(preexisting_a, nullptr);

  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  SpaceBrowserController browser_controller(&registry);

  base::test::TestFuture<BrowserWindowInterface*> window_a_future;
  browser_controller.CreateWindowForSpace("space-child-a", profile_a,
                                          window_a_future.GetCallback());
  BrowserWindowInterface* canonical_a = window_a_future.Get();
  ASSERT_NE(canonical_a, nullptr);
  base::test::TestFuture<BrowserWindowInterface*> window_b_future;
  browser_controller.CreateWindowForSpace("space-child-b", profile_b,
                                          window_b_future.GetCallback());
  BrowserWindowInterface* canonical_b = window_b_future.Get();
  ASSERT_NE(canonical_b, nullptr);

  BrowserWindowInterface* child_a = create_window(profile_a);
  BrowserWindowInterface* child_b = create_window(profile_b);
  BrowserWindowInterface* unbound_window = create_window(unbound_profile);
  ASSERT_NE(child_a, nullptr);
  ASSERT_NE(child_b, nullptr);
  ASSERT_NE(unbound_window, nullptr);

  EXPECT_EQ(canonical_a, registry.GetBrowserWindow("space-child-a"));
  EXPECT_NE(preexisting_a, canonical_a);
  EXPECT_EQ(canonical_b, registry.GetBrowserWindow("space-child-b"));
  // The window that existed before the Space was bound is adopted as a
  // secondary window of that Space, so the canonical selection still wins.
  EXPECT_EQ(std::optional<std::string>("space-child-a"),
            registry.GetSpaceForBrowserWindow(preexisting_a));
  // SP-05: a window created after the Space already has its window is a Space
  // of its own. It gets its own id and stays out of the first Space's binding.
  const std::optional<std::string> child_a_space =
      registry.GetSpaceForBrowserWindow(child_a);
  const std::optional<std::string> child_b_space =
      registry.GetSpaceForBrowserWindow(child_b);
  ASSERT_TRUE(child_a_space.has_value());
  ASSERT_TRUE(child_b_space.has_value());
  EXPECT_NE("space-child-a", *child_a_space);
  EXPECT_NE("space-child-b", *child_b_space);
  EXPECT_EQ(child_a, registry.GetBrowserWindow(*child_a_space));
  EXPECT_EQ(child_b, registry.GetBrowserWindow(*child_b_space));
  EXPECT_EQ(profile_a, registry.GetProfile(*child_a_space));
  EXPECT_EQ(profile_b, registry.GetProfile(*child_b_space));
  EXPECT_FALSE(registry.Find("space-child-a")->child_windows.contains(child_a));
  EXPECT_FALSE(registry.Find("space-child-b")->child_windows.contains(child_b));
  // A Space-layout window of a profile with no Space yet is a Space of its
  // own, like the first window of a fresh profile.
  const std::optional<std::string> unbound_space =
      registry.GetSpaceForBrowserWindow(unbound_window);
  ASSERT_TRUE(unbound_space.has_value());
  EXPECT_EQ(unbound_window, registry.GetBrowserWindow(*unbound_space));
  EXPECT_EQ(unbound_profile, registry.GetProfile(*unbound_space));

#if BUILDFLAG(IS_LINUX)
  ASSERT_TRUE(registry.Find("space-child-a")
                  ->child_windows.at(preexisting_a)
                  .input_event_handler);
  EXPECT_TRUE(registry.Find("space-child-a")
                  ->child_windows.at(preexisting_a)
                  .input_event_handler->is_attached_for_testing());
  // The second window has its own Space and therefore its own input handler.
  ASSERT_TRUE(registry.Find(*child_a_space)->input_event_handler);
  EXPECT_TRUE(registry.Find(*child_a_space)
                  ->input_event_handler->is_attached_for_testing());
#endif

  const base::Time expiry = base::Time::Now() + base::Minutes(5);
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-child-a",
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "agent-child-a",
                .epoch = 3,
                .expires_at = expiry,
                .runtime_generation = 10,
            }));
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease({
                .space_id = "space-child-b",
                .holder = SpaceControlLeaseRegistry::Holder::kAgent,
                .principal_id = "agent-child-b",
                .epoch = 1,
                .expires_at = expiry,
                .runtime_generation = 10,
            }));

  SpaceInputGate input_gate(&registry, &leases);
  // The agent lease of the first Space gates that Space only; the profile's
  // second Space window stays human-controlled and unbound (SP-05).
  EXPECT_EQ(SpaceInputGate::Decision::kAgentOwnsSpace,
            input_gate.CheckHumanInput(canonical_a));
  EXPECT_EQ(SpaceInputGate::Decision::kNoLease,
            input_gate.CheckHumanInput(child_a));
  EXPECT_EQ(SpaceInputGate::Decision::kNoLease,
            input_gate.CheckAgentInput(child_a, "agent-child-a", 3, 10));
  EXPECT_EQ(SpaceInputGate::Decision::kAllowed,
            input_gate.CheckAgentInput(canonical_a, "agent-child-a", 3, 10));
  EXPECT_EQ(SpaceInputGate::Decision::kLeaseStale,
            input_gate.CheckAgentInput(canonical_a, "agent-child-a", 2, 10));
  EXPECT_EQ(SpaceInputGate::Decision::kRuntimeReplaced,
            input_gate.CheckAgentInput(canonical_a, "agent-child-a", 3, 11));
  EXPECT_EQ(SpaceInputGate::Decision::kNoLease,
            input_gate.CheckHumanInput(unbound_window));

  child_a->GetWindow()->Activate();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return child_a->GetWindow()->IsActive(); }));
  EXPECT_EQ(canonical_a, registry.GetBrowserWindow("space-child-a"));
  EXPECT_EQ(child_a_space, registry.GetSpaceForBrowserWindow(child_a));

  CloseBrowserSynchronously(child_a);
  EXPECT_EQ(canonical_a, registry.GetBrowserWindow("space-child-a"));
  // A window-scoped Space exists only as long as its window.
  EXPECT_FALSE(registry.GetSpaceForBrowserWindow(child_a));
  EXPECT_EQ(nullptr, registry.Find(*child_a_space));
  EXPECT_EQ(SpaceInputGate::Decision::kUnknownWindow,
            input_gate.CheckHumanInput(child_a));

  registry.OnProfileWillBeDestroyed(profile_a);
  EXPECT_EQ(nullptr, registry.GetProfile("space-child-a"));
  EXPECT_FALSE(leases.GetLease("space-child-a"));
  EXPECT_EQ(SpaceInputGate::Decision::kUnknownWindow,
            input_gate.CheckHumanInput(canonical_a));
  EXPECT_EQ(SpaceInputGate::Decision::kUnknownWindow,
            input_gate.CheckHumanInput(preexisting_a));
  // The second profile's own agent Space is still gated by its own lease.
  EXPECT_EQ(SpaceInputGate::Decision::kAgentOwnsSpace,
            input_gate.CheckHumanInput(canonical_b));
  EXPECT_EQ(SpaceInputGate::Decision::kAllowed,
            input_gate.CheckAgentInput(canonical_b, "agent-child-b", 1, 10));

  CloseBrowserSynchronously(unbound_window);
  CloseBrowserSynchronously(preexisting_a);
  CloseBrowserSynchronously(canonical_a);
  CloseBrowserSynchronously(child_b);
  CloseBrowserSynchronously(canonical_b);
}

IN_PROC_BROWSER_TEST_F(SpaceProfileManagerBrowserTest,
                       RejectsInvalidSpaceIdsBeforeProfileCreation) {
  SpaceProfileManager profile_manager(g_browser_process->profile_manager());
  base::test::TestFuture<Profile*> future;
  profile_manager.EnsureProfile("", future.GetCallback());
  EXPECT_EQ(nullptr, future.Get());
  EXPECT_TRUE(profile_manager.ProfilePathForSpace("").empty());
}

IN_PROC_BROWSER_TEST_F(
    SpaceProfileManagerBrowserTest,
    ActualProfileDestructionRebindsSpaceAndAppliesNewLeaseEpoch) {
  SpaceProfileManager profile_manager(g_browser_process->profile_manager());

  base::test::TestFuture<Profile*> profile_future;
  profile_manager.EnsureProfile("space-destroyed",
                                profile_future.GetCallback());
  Profile* profile = profile_future.Get();
  ASSERT_NE(profile, nullptr);

  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  ASSERT_EQ(SpaceRegistry::BindResult::kBound,
            registry.BindProfile("space-destroyed", profile));

  SpaceBrowserController browser_controller(&registry);
  base::test::TestFuture<BrowserWindowInterface*> window_future;
  browser_controller.CreateWindowForSpace("space-destroyed", profile,
                                          window_future.GetCallback());
  BrowserWindowInterface* browser_window = window_future.Get();
  ASSERT_NE(browser_window, nullptr);

  const base::Time lease_now = base::Time::Now();
  const SpaceControlLeaseRegistry::Lease lease{
      .space_id = "space-destroyed",
      .holder = SpaceControlLeaseRegistry::Holder::kAgent,
      .principal_id = "agent-destroyed",
      .epoch = 1,
      .expires_at = lease_now + base::Minutes(5),
      .runtime_generation = 9,
  };
  ASSERT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(lease));

  const base::FilePath profile_path = profile->GetPath();
  ProfileDestructionWaiter destruction_waiter(profile);
  CloseBrowserSynchronously(browser_window);
  EXPECT_EQ(nullptr, registry.GetBrowserWindow("space-destroyed"));

  if (!destruction_waiter.destroyed()) {
    g_browser_process->profile_manager()
        ->GetDeleteProfileHelper()
        .MaybeScheduleProfileForDeletion(
            profile_path, base::DoNothing(),
            ProfileMetrics::DELETE_PROFILE_USER_MANAGER);
    destruction_waiter.Wait();
  }

  // Profile destruction signals before all profile-keyed background work has
  // released files in the old profile directory.
  base::ThreadPoolInstance::Get()->FlushForTesting();

  EXPECT_FALSE(leases.GetLease("space-destroyed"));
  EXPECT_EQ(nullptr, registry.GetProfile("space-destroyed"));
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kStaleEpoch,
            leases.ApplyAuthoritativeLease(lease));

  SpaceControlLeaseRegistry::Lease replacement = lease;
  replacement.epoch = 2;

  base::test::TestFuture<Profile*> replacement_profile_future;
  profile_manager.EnsureProfile("space-destroyed",
                                replacement_profile_future.GetCallback());
  Profile* replacement_profile = replacement_profile_future.Get();
  ASSERT_NE(replacement_profile, nullptr);
  EXPECT_EQ(profile_path, replacement_profile->GetPath());
  EXPECT_NE(profile, replacement_profile);
  EXPECT_EQ(SpaceRegistry::BindResult::kBound,
            registry.BindProfile("space-destroyed", replacement_profile));
  EXPECT_EQ(replacement_profile, registry.GetProfile("space-destroyed"));

  base::test::TestFuture<BrowserWindowInterface*> replacement_window_future;
  browser_controller.CreateWindowForSpace(
      "space-destroyed", replacement_profile,
      replacement_window_future.GetCallback());
  BrowserWindowInterface* replacement_window = replacement_window_future.Get();
  ASSERT_NE(replacement_window, nullptr);
  EXPECT_EQ(replacement_profile, replacement_window->GetProfile());
  EXPECT_EQ(replacement_window, registry.GetBrowserWindow("space-destroyed"));
  EXPECT_EQ(std::optional<std::string>("space-destroyed"),
            registry.GetSpaceForBrowserWindow(replacement_window));

  replacement.expires_at = base::Time::Now() + base::Minutes(5);
  EXPECT_EQ(SpaceControlLeaseRegistry::ApplyResult::kApplied,
            leases.ApplyAuthoritativeLease(replacement));
}

IN_PROC_BROWSER_TEST_F(
    SpaceProfileManagerBrowserTest,
    PRE_PreservesIndependentOriginStorageAcrossBrowserRestart) {
  ConfigurePersistenceServer(embedded_test_server(), GetChromeTestDataDir());
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_GT(embedded_test_server()->port(), 0);
  const std::string port = base::NumberToString(embedded_test_server()->port());
  {
    base::ScopedAllowBlockingForTesting allow_blocking;
    ASSERT_TRUE(base::WriteFile(PersistencePortPath(), port));
  }

  SpaceProfileManager profile_manager(g_browser_process->profile_manager());
  base::test::TestFuture<Profile*> alpha_future;
  profile_manager.EnsureProfile("space-storage-alpha",
                                alpha_future.GetCallback());
  Profile* alpha = alpha_future.Get();
  ASSERT_NE(alpha, nullptr);

  base::test::TestFuture<Profile*> beta_future;
  profile_manager.EnsureProfile("space-storage-beta",
                                beta_future.GetCallback());
  Profile* beta = beta_future.Get();
  ASSERT_NE(beta, nullptr);

  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  SpaceBrowserController browser_controller(&registry);
  const GURL origin_url = embedded_test_server()->GetURL(kPersistencePage);

  base::test::TestFuture<BrowserWindowInterface*> alpha_window_future;
  browser_controller.CreateWindowForSpace("space-storage-alpha", alpha,
                                          alpha_window_future.GetCallback());
  BrowserWindowInterface* alpha_window = alpha_window_future.Get();
  ASSERT_NE(alpha_window, nullptr);
  content::WebContents* alpha_contents = WaitForActiveWebContents(alpha_window);
  ASSERT_NE(alpha_contents, nullptr);
  ASSERT_TRUE(content::NavigateToURL(alpha_contents, origin_url));
  EXPECT_EQ(ExpectedPersistenceState("alpha"),
            content::EvalJs(alpha_contents, PersistenceSetupScript("alpha"))
                .ExtractString());

  ProfileDestructionWaiter alpha_destruction(alpha);
  CloseBrowserSynchronously(alpha_window);
  if (!alpha_destruction.destroyed()) {
    alpha_destruction.Wait();
  }
  base::ThreadPoolInstance::Get()->FlushForTesting();

  base::test::TestFuture<BrowserWindowInterface*> beta_window_future;
  browser_controller.CreateWindowForSpace("space-storage-beta", beta,
                                          beta_window_future.GetCallback());
  BrowserWindowInterface* beta_window = beta_window_future.Get();
  ASSERT_NE(beta_window, nullptr);
  content::WebContents* beta_contents = WaitForActiveWebContents(beta_window);
  ASSERT_NE(beta_contents, nullptr);
  ASSERT_TRUE(content::NavigateToURL(beta_contents, origin_url));
  EXPECT_EQ(ExpectedPersistenceState("beta"),
            content::EvalJs(beta_contents, PersistenceSetupScript("beta"))
                .ExtractString());

  ProfileDestructionWaiter beta_destruction(beta);
  CloseBrowserSynchronously(beta_window);
  if (!beta_destruction.destroyed()) {
    beta_destruction.Wait();
  }
  base::ThreadPoolInstance::Get()->FlushForTesting();
}

IN_PROC_BROWSER_TEST_F(SpaceProfileManagerBrowserTest,
                       PreservesIndependentOriginStorageAcrossBrowserRestart) {
  std::string port_string;
  {
    base::ScopedAllowBlockingForTesting allow_blocking;
    ASSERT_TRUE(base::ReadFileToString(PersistencePortPath(), &port_string));
  }
  int port = 0;
  ASSERT_TRUE(base::StringToInt(port_string, &port));
  ASSERT_GT(port, 0);

  ConfigurePersistenceServer(embedded_test_server(), GetChromeTestDataDir());
  ASSERT_TRUE(embedded_test_server()->Start(port));

  SpaceProfileManager profile_manager(g_browser_process->profile_manager());
  base::test::TestFuture<Profile*> alpha_future;
  profile_manager.EnsureProfile("space-storage-alpha",
                                alpha_future.GetCallback());
  Profile* alpha = alpha_future.Get();
  ASSERT_NE(alpha, nullptr);

  base::test::TestFuture<Profile*> beta_future;
  profile_manager.EnsureProfile("space-storage-beta",
                                beta_future.GetCallback());
  Profile* beta = beta_future.Get();
  ASSERT_NE(beta, nullptr);

  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  SpaceBrowserController browser_controller(&registry);
  const GURL origin_url = embedded_test_server()->GetURL(kPersistencePage);

  base::test::TestFuture<BrowserWindowInterface*> alpha_window_future;
  browser_controller.CreateWindowForSpace("space-storage-alpha", alpha,
                                          alpha_window_future.GetCallback());
  BrowserWindowInterface* alpha_window = alpha_window_future.Get();
  ASSERT_NE(alpha_window, nullptr);
  content::WebContents* alpha_contents = WaitForActiveWebContents(alpha_window);
  ASSERT_NE(alpha_contents, nullptr);
  ASSERT_TRUE(content::NavigateToURL(alpha_contents, origin_url));
  EXPECT_EQ(
      ExpectedPersistenceState("alpha"),
      content::EvalJs(alpha_contents, kPersistenceReadScript).ExtractString());

  ProfileDestructionWaiter alpha_destruction(alpha);
  CloseBrowserSynchronously(alpha_window);
  if (!alpha_destruction.destroyed()) {
    alpha_destruction.Wait();
  }

  base::test::TestFuture<BrowserWindowInterface*> beta_window_future;
  browser_controller.CreateWindowForSpace("space-storage-beta", beta,
                                          beta_window_future.GetCallback());
  BrowserWindowInterface* beta_window = beta_window_future.Get();
  ASSERT_NE(beta_window, nullptr);
  content::WebContents* beta_contents = WaitForActiveWebContents(beta_window);
  ASSERT_NE(beta_contents, nullptr);
  ASSERT_TRUE(content::NavigateToURL(beta_contents, origin_url));
  EXPECT_EQ(
      ExpectedPersistenceState("beta"),
      content::EvalJs(beta_contents, kPersistenceReadScript).ExtractString());

  ProfileDestructionWaiter beta_destruction(beta);
  CloseBrowserSynchronously(beta_window);
  if (!beta_destruction.destroyed()) {
    beta_destruction.Wait();
  }
  base::ThreadPoolInstance::Get()->FlushForTesting();
}

IN_PROC_BROWSER_TEST_F(
    SpaceProfileManagerBrowserTest,
    PreservesIndependentOriginStorageAcrossProfileUnloadAndReopen) {
  ConfigurePersistenceServer(embedded_test_server(), GetChromeTestDataDir());
  ASSERT_TRUE(embedded_test_server()->Start());

  SpaceProfileManager profile_manager(g_browser_process->profile_manager());

  base::test::TestFuture<Profile*> alpha_future;
  profile_manager.EnsureProfile("space-storage-alpha",
                                alpha_future.GetCallback());
  Profile* alpha = alpha_future.Get();
  ASSERT_NE(alpha, nullptr);

  base::test::TestFuture<Profile*> beta_future;
  profile_manager.EnsureProfile("space-storage-beta",
                                beta_future.GetCallback());
  Profile* beta = beta_future.Get();
  ASSERT_NE(beta, nullptr);

  SpaceControlLeaseRegistry leases;
  SpaceRegistry registry(&leases);
  SpaceBrowserController browser_controller(&registry);

  const GURL origin_url = embedded_test_server()->GetURL(kPersistencePage);

  base::test::TestFuture<BrowserWindowInterface*> alpha_window_future;
  browser_controller.CreateWindowForSpace("space-storage-alpha", alpha,
                                          alpha_window_future.GetCallback());
  BrowserWindowInterface* alpha_window = alpha_window_future.Get();
  ASSERT_NE(alpha_window, nullptr);
  content::WebContents* alpha_contents = WaitForActiveWebContents(alpha_window);
  ASSERT_NE(alpha_contents, nullptr);
  ASSERT_TRUE(content::NavigateToURL(alpha_contents, origin_url));
  EXPECT_EQ(ExpectedPersistenceState("alpha"),
            content::EvalJs(alpha_contents, PersistenceSetupScript("alpha"))
                .ExtractString());

  // With kDestroyProfileOnBrowserClose enabled, closing the last window for a
  // non-ephemeral profile destroys the in-memory Profile while preserving its
  // stable directory. This is intentionally an in-process unload/reopen test,
  // not a browser-process restart test.
  const base::FilePath alpha_path = alpha->GetPath();
  ProfileDestructionWaiter alpha_destruction(alpha);
  CloseBrowserSynchronously(alpha_window);
  if (!alpha_destruction.destroyed()) {
    alpha_destruction.Wait();
  }
  base::ThreadPoolInstance::Get()->FlushForTesting();

  base::test::TestFuture<BrowserWindowInterface*> beta_window_future;
  browser_controller.CreateWindowForSpace("space-storage-beta", beta,
                                          beta_window_future.GetCallback());
  BrowserWindowInterface* beta_window = beta_window_future.Get();
  ASSERT_NE(beta_window, nullptr);
  content::WebContents* beta_contents = WaitForActiveWebContents(beta_window);
  ASSERT_NE(beta_contents, nullptr);
  ASSERT_TRUE(content::NavigateToURL(beta_contents, origin_url));
  EXPECT_EQ(ExpectedPersistenceState("beta"),
            content::EvalJs(beta_contents, PersistenceSetupScript("beta"))
                .ExtractString());

  const base::FilePath beta_path = beta->GetPath();
  ProfileDestructionWaiter beta_destruction(beta);
  CloseBrowserSynchronously(beta_window);
  if (!beta_destruction.destroyed()) {
    beta_destruction.Wait();
  }
  base::ThreadPoolInstance::Get()->FlushForTesting();

  base::test::TestFuture<Profile*> reopened_alpha_future;
  profile_manager.EnsureProfile("space-storage-alpha",
                                reopened_alpha_future.GetCallback());
  Profile* reopened_alpha = reopened_alpha_future.Get();
  ASSERT_NE(reopened_alpha, nullptr);
  EXPECT_EQ(alpha_path, reopened_alpha->GetPath());
  EXPECT_NE(alpha, reopened_alpha);

  base::test::TestFuture<Profile*> reopened_beta_future;
  profile_manager.EnsureProfile("space-storage-beta",
                                reopened_beta_future.GetCallback());
  Profile* reopened_beta = reopened_beta_future.Get();
  ASSERT_NE(reopened_beta, nullptr);
  EXPECT_EQ(beta_path, reopened_beta->GetPath());
  EXPECT_NE(beta, reopened_beta);

  base::test::TestFuture<BrowserWindowInterface*> reopened_alpha_window_future;
  browser_controller.CreateWindowForSpace(
      "space-storage-alpha", reopened_alpha,
      reopened_alpha_window_future.GetCallback());
  BrowserWindowInterface* reopened_alpha_window =
      reopened_alpha_window_future.Get();
  ASSERT_NE(reopened_alpha_window, nullptr);
  content::WebContents* reopened_alpha_contents =
      WaitForActiveWebContents(reopened_alpha_window);
  ASSERT_NE(reopened_alpha_contents, nullptr);
  ASSERT_TRUE(content::NavigateToURL(reopened_alpha_contents, origin_url));

  base::test::TestFuture<BrowserWindowInterface*> reopened_beta_window_future;
  browser_controller.CreateWindowForSpace(
      "space-storage-beta", reopened_beta,
      reopened_beta_window_future.GetCallback());
  BrowserWindowInterface* reopened_beta_window =
      reopened_beta_window_future.Get();
  ASSERT_NE(reopened_beta_window, nullptr);
  content::WebContents* reopened_beta_contents =
      WaitForActiveWebContents(reopened_beta_window);
  ASSERT_NE(reopened_beta_contents, nullptr);
  ASSERT_TRUE(content::NavigateToURL(reopened_beta_contents, origin_url));

  EXPECT_EQ(ExpectedPersistenceState("alpha"),
            content::EvalJs(reopened_alpha_contents, kPersistenceReadScript)
                .ExtractString());
  EXPECT_EQ(ExpectedPersistenceState("beta"),
            content::EvalJs(reopened_beta_contents, kPersistenceReadScript)
                .ExtractString());
}

}  // namespace cloud_chrome::spaces
