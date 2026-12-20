// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Browser tests for CloudTabSyncService (design 04-account-sync, sections D
// and E) against a fake launcher on an EmbeddedTestServer: the upload of the
// open tabs of local Spaces, "Sync open tabs" off sending nothing, the
// "Other devices" rows of the command bar, and the profile list.

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/run_loop.h"
#include "base/strings/string_number_conversions.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/run_until.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/test_future.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/account/cloud_account_service.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_features.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_service.h"
#include "chrome/browser/cloud_chrome/launcher/cloud_launcher_client.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/cloud_chrome/spaces/space_registry.h"
#include "chrome/browser/cloud_chrome/sync/cloud_sync_account_source.h"
#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_model.h"
#include "chrome/browser/cloud_chrome/sync/cloud_tab_sync_service.h"
#include "chrome/browser/global_features.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_avatar_icon_util.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/sync/sync_service_factory.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/embedder_browser_window_features.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "components/prefs/pref_service.h"
#include "components/sync/base/user_selectable_type.h"
#include "components/sync/service/sync_service_impl.h"
#include "components/sync/service/sync_service.h"
#include "components/sync/service/sync_user_settings.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/base/url_util.h"
#include "net/dns/mock_host_resolver.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "net/traffic_annotation/network_traffic_annotation_test_helper.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "ui/base/base_window.h"
#include "url/gurl.h"

namespace cloud_chrome::tab_sync {
namespace {

using account::CloudAccountService;
using command_bar::CommandBarItem;
using command_bar::CommandBarItemKind;
using command_bar::CommandBarService;
using command_bar::CommandBarSnapshot;

constexpr char kInstallId[] = "0b6f7c1e-8f3a-4a7e-9a52-3c1d2b4e5f60";
constexpr char kInstallToken[] =
    "cci_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQ";
constexpr char kSessionToken[] = "session-token-0123456789abcdefghijklmnop";
constexpr char kEmail[] = "ada@example.test";
constexpr char kSubject[] = "https://example.test/auth#user-1";
constexpr char kState[] = "state-0123456789abcdefghijklmnopq";
constexpr char kCode[] = "code-0123456789abcdefghijklmnop";
constexpr char kFlowId[] = "flow-0123456789abcdefghijklmnop";

// The page the "other device" has open.
constexpr char kRemoteDeviceName[] = "Desktop";
constexpr char kRemoteSpaceName[] = "Research";
constexpr char kRemoteTitle[] = "Rust book";
constexpr char kRemoteUrl[] = "https://doc.rust-lang.org/book/";

struct Recorded {
  std::string method;
  std::string path;
  std::string bearer;
  std::string body;
};

void SpinFor(base::TimeDelta delay) {
  base::RunLoop run_loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), delay);
  run_loop.Run();
}

CommandBarService* GetBar(BrowserWindowInterface* window) {
  EmbedderBrowserWindowFeatures* features =
      EmbedderBrowserWindowFeatures::From(window);
  return features ? features->command_bar_service() : nullptr;
}

class SnapshotRecorder : public CommandBarService::Observer {
 public:
  explicit SnapshotRecorder(CommandBarService* service)
      : service_(service->GetWeakPtr()) {
    service->AddObserver(this);
  }
  ~SnapshotRecorder() override {
    if (service_) {
      service_->RemoveObserver(this);
    }
  }
  const std::vector<CommandBarSnapshot>& snapshots() const {
    return snapshots_;
  }
  void OnItemsChanged(const CommandBarSnapshot& snapshot) override {
    snapshots_.push_back(snapshot);
  }
  void OnReset() override {}

 private:
  base::WeakPtr<CommandBarService> service_;
  std::vector<CommandBarSnapshot> snapshots_;
};

std::vector<const CommandBarItem*> RowsOfKind(const CommandBarSnapshot& snapshot,
                                              CommandBarItemKind kind) {
  std::vector<const CommandBarItem*> rows;
  for (const CommandBarItem& item : snapshot.items) {
    if (item.kind == kind) {
      rows.push_back(&item);
    }
  }
  return rows;
}

// Stands in for https://cloudchromium.w3dev.app. Like the real site it serves
// only the trailing-slash routes.
class CloudTabSyncBrowserTest : public InProcessBrowserTest {
 public:
  CloudTabSyncBrowserTest() {
    feature_list_.InitAndEnableFeature(command_bar::kCloudChromeCommandBar);
  }

 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    InProcessBrowserTest::SetUpCommandLine(command_line);
    launcher_.RegisterRequestHandler(base::BindRepeating(
        &CloudTabSyncBrowserTest::Serve, base::Unretained(this)));
    ASSERT_TRUE(launcher_.InitializeAndListen());
    command_line->AppendSwitchASCII(
        "cloudchromium-launcher-origin-for-testing",
        launcher_.base_url().GetWithEmptyPath().spec());
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
    // Upload at most every 200 ms and poll every 200 ms, without a focused
    // window.
    command_line->AppendSwitchASCII("cloud-chrome-tab-sync-for-testing",
                                    "200,200");
  }

  void SetUpOnMainThread() override {
    launcher_.StartAcceptingConnections();
    host_resolver()->AddRule("*", "127.0.0.1");
    ASSERT_TRUE(embedded_test_server()->Start());
    InProcessBrowserTest::SetUpOnMainThread();
  }

  void TearDownOnMainThread() override {
    approval_loader_.reset();
    EXPECT_TRUE(launcher_.ShutdownAndWaitUntilComplete());
    InProcessBrowserTest::TearDownOnMainThread();
  }

  // --- The fake launcher ---

  std::unique_ptr<net::test_server::HttpResponse> Serve(
      const net::test_server::HttpRequest& request) {
    auto response = std::make_unique<net::test_server::BasicHttpResponse>();
    response->set_content_type("application/json");
    const std::string bearer = Header(request, "Authorization");
    const std::string path(request.GetURL().path());

    if (path.starts_with("/api/sync/")) {
      {
        base::AutoLock lock(lock_);
        recorded_.push_back(Recorded{
            request.method == net::test_server::METHOD_PUT
                ? "PUT"
                : (request.method == net::test_server::METHOD_DELETE
                       ? "DELETE"
                       : "GET"),
            request.relative_url, bearer, request.content});
      }
      // Sync speaks with the install's own token, which does not expire like
      // the product session does.
      if (bearer != std::string("Bearer ") + kInstallToken) {
        response->set_code(net::HTTP_UNAUTHORIZED);
        response->set_content("{\"errorCode\":\"NOT_AUTHORIZED\"}");
        return response;
      }
      if (path == "/api/sync/spaces/") {
        if (request.method == net::test_server::METHOD_PUT) {
          response->set_content("{\"status\":\"stored\"}");
        } else {
          base::AutoLock lock(lock_);
          response->set_content(devices_json_);
        }
      } else if (path.starts_with("/api/sync/profiles/") &&
                 request.method == net::test_server::METHOD_DELETE) {
        // DELETE /api/sync/profiles/<id>/ : the profile becomes a tombstone.
        const std::string id = path.substr(
            std::string_view("/api/sync/profiles/").size(),
            path.size() - std::string_view("/api/sync/profiles//").size());
        base::AutoLock lock(lock_);
        const int status = delete_status_.load();
        response->set_code(static_cast<net::HttpStatusCode>(status));
        if (status == 200) {
          MarkProfileDeletedLocked(id);
          response->set_content("{\"status\":\"deleted\"}");
        }
      } else if (path == "/api/sync/profiles/") {
        base::AutoLock lock(lock_);
        if (request.method == net::test_server::METHOD_PUT) {
          const std::optional<base::DictValue> body =
              base::JSONReader::ReadDict(request.content, base::JSON_PARSE_RFC);
          if (const base::ListValue* list =
                  body ? body->FindList("profiles") : nullptr) {
            for (const base::Value& entry : *list) {
              const base::DictValue& dict = entry.GetDict();
              profiles_[*dict.FindString("profileSyncId")] = dict.Clone();
            }
          }
        }
        base::ListValue all;
        for (const auto& [id, dict] : profiles_) {
          all.Append(dict.Clone());
        }
        base::DictValue reply;
        reply.Set("profiles", std::move(all));
        std::string json;
        base::JSONWriter::Write(reply, &json);
        response->set_content(json);
      } else {
        response->set_code(net::HTTP_NOT_FOUND);
      }
      return response;
    }

    if (request.method != net::test_server::METHOD_POST) {
      response->set_code(net::HTTP_FORBIDDEN);
      return response;
    }
    const std::optional<base::DictValue> body =
        base::JSONReader::ReadDict(request.content, base::JSON_PARSE_RFC);
    if (path == "/api/installs/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(std::string("{\"installId\":\"") + kInstallId +
                            "\",\"installToken\":\"" + kInstallToken + "\"}");
    } else if (path == "/api/product/login/start/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          std::string("{\"flowId\":\"") + kFlowId + "\",\"state\":\"" + kState +
          "\",\"authorizationUrl\":\"" +
          launcher_
              .GetURL(std::string("/auth/authorize?flow=") + kFlowId +
                      "&state=" + kState)
              .spec() +
          "\"}");
    } else if (path == "/api/product/login/complete/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          std::string("{\"sessionId\":\"") + kSessionToken +
          "\",\"subjectId\":\"" + kSubject + "\",\"email\":\"" + kEmail +
          "\",\"credentialType\":\"product-session\",\"expiresAtMs\":" +
          base::NumberToString(
              (base::Time::Now() + base::Seconds(session_lifetime_seconds_.load()))
                  .InMillisecondsFSinceUnixEpoch()) +
          "}");
    } else if (path == "/api/installs/link/") {
      response->set_content("{\"status\":\"linked\"}");
    } else if (path == "/api/installs/unlink/") {
      response->set_content("{\"status\":\"unlinked\"}");
    } else if (path == "/api/product/logout/") {
      response->set_content("{\"status\":\"revoked\"}");
    } else {
      response->set_code(net::HTTP_NOT_FOUND);
    }
    return response;
  }

  static std::string Header(const net::test_server::HttpRequest& request,
                            const std::string& name) {
    const auto it = request.headers.find(name);
    return it == request.headers.end() ? std::string() : it->second;
  }

  std::vector<Recorded> Requests(std::string_view method,
                                 std::string_view path_prefix) {
    base::AutoLock lock(lock_);
    std::vector<Recorded> result;
    for (const Recorded& request : recorded_) {
      if (request.method == method && request.path.starts_with(path_prefix)) {
        result.push_back(request);
      }
    }
    return result;
  }

  size_t Count(std::string_view method, std::string_view path_prefix) {
    return Requests(method, path_prefix).size();
  }

  // The profile IDs the sync engines sent protocol commands for
  // (POST /api/sync/<id>/command/; the recorder files non-PUTs under "GET").
  std::set<std::string> CommandIds() {
    std::set<std::string> ids;
    for (const Recorded& request : Requests("GET", "/api/sync/")) {
      const std::string_view tail = std::string_view(request.path).substr(
          std::string_view("/api/sync/").size());
      const size_t slash = tail.find('/');
      if (slash != std::string_view::npos &&
          tail.substr(slash).starts_with("/command")) {
        ids.insert(std::string(tail.substr(0, slash)));
      }
    }
    return ids;
  }

  size_t SyncRequestCount() {
    base::AutoLock lock(lock_);
    return recorded_.size();
  }

  void SetDevicesJson(std::string json) {
    base::AutoLock lock(lock_);
    devices_json_ = std::move(json);
  }

  // What the account does when another device (or this one) deletes a profile:
  // the row stays as a tombstone with nothing of the profile in it.
  void MarkProfileDeletedLocked(const std::string& id) {
    base::DictValue dict;
    dict.Set("profileSyncId", id);
    dict.Set("name", "Deleted profile");
    dict.Set("avatarIndex", 0);
    dict.Set("deleted", true);
    dict.Set("hidden", false);
    profiles_[id] = std::move(dict);
  }

  void DeleteAccountProfile(const std::string& id) {
    base::AutoLock lock(lock_);
    MarkProfileDeletedLocked(id);
  }

  void AddAccountProfile(const std::string& id,
                         const std::string& name,
                         int avatar) {
    base::DictValue dict;
    dict.Set("profileSyncId", id);
    dict.Set("name", name);
    dict.Set("avatarIndex", avatar);
    dict.Set("deleted", false);
    base::AutoLock lock(lock_);
    profiles_[id] = std::move(dict);
  }

  // The remote device the fake reports.
  std::string RemoteDevicesJson() {
    return std::string("{\"devices\":[{\"installId\":\"other-install\","
                       "\"deviceName\":\"") +
           kRemoteDeviceName + "\",\"updatedAt\":\"2026-12-18T10:00:00.000Z\","
           "\"spaces\":[{\"spaceId\":\"s1\",\"name\":\"" +
           kRemoteSpaceName + "\",\"tabs\":[{\"title\":\"" + kRemoteTitle +
           "\",\"url\":\"" + kRemoteUrl + "\",\"active\":true}]}]}]}";
  }

  // --- Sign-in ---

  CloudAccountService* account() { return CloudAccountService::Get(); }
  CloudTabSyncService* sync() { return CloudTabSyncService::Get(); }

  void ApproveInBrowser(const GURL& authorization) {
    std::string state;
    ASSERT_TRUE(net::GetValueForKeyInQuery(authorization, "state", &state));
    auto request = std::make_unique<network::ResourceRequest>();
    request->url = GURL(std::string("http://127.0.0.1:49152/callback?code=") +
                        kCode + "&state=" + state);
    approval_loader_ = network::SimpleURLLoader::Create(
        std::move(request), TRAFFIC_ANNOTATION_FOR_TESTS);
    approval_loader_->DownloadToString(
        g_browser_process->shared_url_loader_factory().get(),
        base::BindOnce([](std::optional<std::string>) {}), 4096);
  }

  bool SignInAndWaitForLink() {
    base::test::TestFuture<bool, const std::string&> result;
    account()->SignIn(
        base::BindOnce(&CloudTabSyncBrowserTest::ApproveInBrowser,
                       base::Unretained(this)),
        result.GetCallback());
    if (!result.Get<0>()) {
      return false;
    }
    return base::test::RunUntil([&] { return account()->linked(); });
  }

  // --- Spaces and tabs ---

  spaces::SpaceBrowserService* space_service() {
    return g_browser_process->GetFeatures()->space_browser_service();
  }

  std::string CreateLocalSpace() {
    const std::vector<std::string> before =
        space_service()->registry()->GetSpaceIds();
    space_service()->CreateLocalSpace();
    std::string created_id;
    const bool ready = base::test::RunUntil([&] {
      for (const std::string& id : space_service()->registry()->GetSpaceIds()) {
        if (id.starts_with("local-") &&
            std::ranges::find(before, id) == before.end() &&
            space_service()->registry()->GetBrowserWindow(id) &&
            space_service()->registry()->GetProfile(id)) {
          created_id = id;
          return true;
        }
      }
      return false;
    });
    return ready ? created_id : std::string();
  }

  BrowserWindowInterface* WindowOf(const std::string& space_id) {
    return space_service()->registry()->GetBrowserWindow(space_id);
  }

  // Every registered Space's profile, so a test can switch tab sync for all.
  void SetTabSyncForAllSpaces(bool enabled) {
    for (const std::string& id : space_service()->registry()->GetSpaceIds()) {
      if (Profile* profile = space_service()->registry()->GetProfile(id)) {
        profile->GetPrefs()->SetBoolean(prefs::kCloudChromeTabSyncEnabled,
                                        enabled);
      }
    }
  }

  content::WebContents* OpenTab(BrowserWindowInterface* window,
                                const GURL& url) {
    auto contents = content::WebContents::Create(
        content::WebContents::CreateParams(window->GetProfile()));
    content::WebContents* raw = contents.get();
    window->GetTabStripModel()->AppendWebContents(std::move(contents),
                                                  /*foreground=*/false);
    EXPECT_TRUE(content::NavigateToURL(raw, url));
    return raw;
  }

  // The spaces array of an upload body, or null.
  static std::optional<base::DictValue> ParseBody(const Recorded& request) {
    return base::JSONReader::ReadDict(request.body, base::JSON_PARSE_RFC);
  }

  // The tab URLs the newest upload reports for `space_id`; nullopt when it
  // does not list the Space.
  std::optional<std::vector<std::string>> LastUploadedUrls(
      const std::string& space_id) {
    const std::vector<Recorded> puts = Requests("PUT", "/api/sync/spaces/");
    if (puts.empty()) {
      return std::nullopt;
    }
    const std::optional<base::DictValue> body = ParseBody(puts.back());
    const base::ListValue* spaces = body ? body->FindList("spaces") : nullptr;
    if (!spaces) {
      return std::nullopt;
    }
    for (const base::Value& entry : *spaces) {
      const base::DictValue& space = entry.GetDict();
      if (*space.FindString("spaceId") != space_id) {
        continue;
      }
      std::vector<std::string> urls;
      for (const base::Value& tab : *space.FindList("tabs")) {
        urls.push_back(*tab.GetDict().FindString("url"));
      }
      return urls;
    }
    return std::nullopt;
  }

  GURL Page(const std::string& path) {
    return embedded_test_server()->GetURL("a.test", path);
  }

  net::EmbeddedTestServer launcher_;
  std::unique_ptr<network::SimpleURLLoader> approval_loader_;
  base::Lock lock_;
  std::vector<Recorded> recorded_;
  std::atomic<int> session_lifetime_seconds_{24 * 3600};
  // The status of DELETE /api/sync/profiles/<id>/.
  std::atomic<int> delete_status_{200};
  std::string devices_json_ = "{\"devices\":[]}";
  std::map<std::string, base::DictValue> profiles_;
  base::test::ScopedFeatureList feature_list_;
};

// While signed out, nothing about tabs or profiles leaves the browser.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest, SignedOutSendsNothing) {
  ASSERT_TRUE(base::test::RunUntil([&] { return account()->loaded(); }));
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  OpenTab(WindowOf(space_id), Page("/title2.html"));
  SpinFor(base::Seconds(1));
  EXPECT_FALSE(sync()->active());
  EXPECT_EQ(0u, SyncRequestCount());
}

// Open tabs upload: titles and addresses of the Space's tabs, without
// fragments, without chrome:// pages and without incognito windows; again only
// when something changed.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest,
                       UploadsOpenTabsOfLocalSpacesWhenTheyChange) {
  ASSERT_TRUE(SignInAndWaitForLink());
  EXPECT_TRUE(sync()->active());

  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  ASSERT_NE(nullptr, window);

  OpenTab(window, Page("/title2.html#section"));
  OpenTab(window, GURL("chrome://version/"));
  // An incognito window of the same profile family never syncs.
  BrowserWindowInterface* incognito = CreateIncognitoBrowser(window->GetProfile());
  ASSERT_TRUE(content::NavigateToURL(
      incognito->GetTabStripModel()->GetActiveWebContents(),
      Page("/title3.html")));

  const std::string expected = Page("/title2.html").spec();
  ASSERT_TRUE(base::test::RunUntil([&] {
    const auto urls = LastUploadedUrls(space_id);
    return urls && std::ranges::find(*urls, expected) != urls->end();
  }));

  const std::vector<Recorded> puts = Requests("PUT", "/api/sync/spaces/");
  const Recorded& upload = puts.back();
  EXPECT_EQ(std::string("Bearer ") + kInstallToken, upload.bearer);
  const std::optional<base::DictValue> body = ParseBody(upload);
  ASSERT_TRUE(body);
  EXPECT_EQ(kInstallId, *body->FindString("installId"));
  EXPECT_FALSE(body->FindString("deviceName")->empty());
  // No fragment, no browser page, nothing from the incognito window.
  EXPECT_EQ(std::string::npos, upload.body.find("#section"));
  EXPECT_EQ(std::string::npos, upload.body.find("chrome://"));
  EXPECT_EQ(std::string::npos, upload.body.find("title3.html"));
  // The Space and its title are in the snapshot.
  const base::ListValue* spaces = body->FindList("spaces");
  ASSERT_TRUE(spaces);
  const base::DictValue* ours = nullptr;
  for (const base::Value& entry : *spaces) {
    if (*entry.GetDict().FindString("spaceId") == space_id) {
      ours = &entry.GetDict();
    }
  }
  ASSERT_NE(nullptr, ours);
  EXPECT_FALSE(ours->FindString("name")->empty());
  bool saw_title = false;
  for (const base::Value& tab : *ours->FindList("tabs")) {
    if (*tab.GetDict().FindString("url") == expected) {
      saw_title = *tab.GetDict().FindString("title") == "Title Of Awesomeness";
    }
  }
  // The title is reported once the page set it; it may still be the address in
  // the first upload.
  if (!saw_title) {
    ASSERT_TRUE(base::test::RunUntil([&] {
      const std::vector<Recorded> latest = Requests("PUT", "/api/sync/spaces/");
      return latest.back().body.find("Title Of Awesomeness") !=
             std::string::npos;
    }));
  }

  // Unchanged tabs upload nothing, however many ticks pass.
  SpinFor(base::Seconds(1));
  const size_t settled = Count("PUT", "/api/sync/spaces/");
  SpinFor(base::Milliseconds(1500));
  EXPECT_EQ(settled, Count("PUT", "/api/sync/spaces/"));

  // A change uploads again.
  OpenTab(window, Page("/simple.html"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return Count("PUT", "/api/sync/spaces/") > settled;
  }));
  const auto urls = LastUploadedUrls(space_id);
  ASSERT_TRUE(urls);
  EXPECT_NE(urls->end(), std::ranges::find(*urls, Page("/simple.html").spec()));

  CloseBrowserSynchronously(incognito);
}

// "Sync open tabs" off: no tabs are sent. Turning it off after tabs were sent
// takes them off the account with one empty snapshot.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest,
                       ToggleOffSendsNoTabsAndTakesOldOnesBack) {
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  OpenTab(window, Page("/title2.html"));
  SetTabSyncForAllSpaces(false);

  ASSERT_TRUE(SignInAndWaitForLink());
  // Sync is alive (it polled) and sent no tabs.
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Count("GET", "/api/sync/spaces/") >= 2; }));
  SpinFor(base::Milliseconds(1500));
  EXPECT_EQ(0u, Count("PUT", "/api/sync/spaces/"));

  // On again: the tabs go up.
  SetTabSyncForAllSpaces(true);
  const std::string expected = Page("/title2.html").spec();
  ASSERT_TRUE(base::test::RunUntil([&] {
    const auto urls = LastUploadedUrls(space_id);
    return urls && std::ranges::find(*urls, expected) != urls->end();
  }));

  // Off again: one empty snapshot, then nothing more.
  SetTabSyncForAllSpaces(false);
  ASSERT_TRUE(base::test::RunUntil([&] {
    const std::vector<Recorded> puts = Requests("PUT", "/api/sync/spaces/");
    const std::optional<base::DictValue> body = ParseBody(puts.back());
    return body && body->FindList("spaces") &&
           body->FindList("spaces")->empty();
  }));
  const std::vector<Recorded> cleared = Requests("PUT", "/api/sync/spaces/");
  EXPECT_EQ(std::string::npos, cleared.back().body.find("title2.html"));
  SpinFor(base::Milliseconds(1500));
  EXPECT_EQ(cleared.size(), Count("PUT", "/api/sync/spaces/"));
}

// Signing out stops sync at once: nothing more is sent or polled, and the
// other devices' tabs are dropped from memory.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest, SignOutStopsSyncAndClearsDevices) {
  SetDevicesJson(RemoteDevicesJson());
  ASSERT_TRUE(SignInAndWaitForLink());
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  OpenTab(WindowOf(space_id), Page("/title2.html"));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return Count("PUT", "/api/sync/spaces/") >= 1 && !sync()->devices().empty();
  }));

  base::test::TestFuture<bool> signed_out;
  account()->SignOut(signed_out.GetCallback());
  ASSERT_TRUE(signed_out.Get());
  EXPECT_FALSE(sync()->active());
  EXPECT_TRUE(sync()->devices().empty());
  EXPECT_TRUE(sync()->account_profiles().empty());

  const size_t after_sign_out = SyncRequestCount();
  OpenTab(WindowOf(space_id), Page("/simple.html"));
  SpinFor(base::Seconds(1));
  EXPECT_EQ(after_sign_out, SyncRequestCount());
}

// The product session runs out within minutes to hours; sync goes on, with the
// install's token, for as long as the install is linked.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest, SyncContinuesAfterTheSessionExpires) {
  session_lifetime_seconds_ = 2;
  SetDevicesJson(RemoteDevicesJson());
  ASSERT_TRUE(SignInAndWaitForLink());
  ASSERT_TRUE(base::test::RunUntil([&] { return !account()->session_valid(); }));
  EXPECT_TRUE(account()->signed_in());
  EXPECT_TRUE(sync()->active());

  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  OpenTab(WindowOf(space_id), Page("/title2.html"));
  const std::string expected = Page("/title2.html").spec();
  ASSERT_TRUE(base::test::RunUntil([&] {
    const auto urls = LastUploadedUrls(space_id);
    return urls && std::ranges::find(*urls, expected) != urls->end();
  }));
  EXPECT_FALSE(sync()->devices().empty());
  EXPECT_EQ(std::string("Bearer ") + kInstallToken,
            Requests("PUT", "/api/sync/spaces/").back().bearer);
}

// The other devices' tabs appear in the command bar's "Other devices" section;
// "Open here" opens one in a new tab of the Space.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest,
                       OtherDevicesRowsInTheCommandBarOpenHere) {
  SetDevicesJson(RemoteDevicesJson());
  ASSERT_TRUE(SignInAndWaitForLink());
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  window->GetWindow()->Show();
  window->GetWindow()->Activate();
  ASSERT_TRUE(base::test::RunUntil([&] { return !sync()->devices().empty(); }));
  ASSERT_EQ(1u, sync()->devices().size());
  EXPECT_EQ(kRemoteDeviceName, sync()->devices()[0].device_name);

  ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));
  CommandBarService* bar = GetBar(window);
  ASSERT_NE(nullptr, bar);
  ASSERT_TRUE(bar->IsShowing());
  SnapshotRecorder recorder(bar);
  ASSERT_TRUE(bar->Query(bar->show_id(), 2'000'000, ""));
  ASSERT_FALSE(recorder.snapshots().empty());
  const CommandBarSnapshot& snapshot = recorder.snapshots().back();

  const auto rows = RowsOfKind(snapshot, CommandBarItemKind::kRemoteTab);
  ASSERT_EQ(1u, rows.size());
  EXPECT_EQ(kRemoteTitle, rows[0]->title);
  EXPECT_EQ(std::string(kRemoteDeviceName) + " · " + kRemoteSpaceName,
            rows[0]->subtitle);
  EXPECT_EQ("Other devices", rows[0]->space_label);
  EXPECT_TRUE(rows[0]->enabled);
  // The page is given no address and no id of another device's Space.
  EXPECT_TRUE(rows[0]->url.empty());
  // The Space is not paired with a Cloud Space: no move row.
  EXPECT_TRUE(RowsOfKind(snapshot, CommandBarItemKind::kRemoteTabMove).empty());

  TabStripModel* tabs = window->GetTabStripModel();
  const int before = tabs->count();
  const auto result = bar->Execute(bar->show_id(), rows[0]->id);
  EXPECT_EQ(command_bar::CommandBarErrorCode::kOk, result.error);
  ASSERT_TRUE(base::test::RunUntil([&] { return tabs->count() == before + 1; }));
  content::WebContents* opened = tabs->GetActiveWebContents();
  ASSERT_NE(nullptr, opened);
  EXPECT_EQ(GURL(kRemoteUrl), opened->GetVisibleURL());
}

// A Space whose own "Sync open tabs" is off shows no Other devices section.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest,
                       NoOtherDevicesRowsWhenTabSyncIsOff) {
  SetDevicesJson(RemoteDevicesJson());
  ASSERT_TRUE(SignInAndWaitForLink());
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  window->GetWindow()->Show();
  window->GetWindow()->Activate();
  ASSERT_TRUE(base::test::RunUntil([&] { return !sync()->devices().empty(); }));
  window->GetProfile()->GetPrefs()->SetBoolean(
      prefs::kCloudChromeTabSyncEnabled, false);

  ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));
  CommandBarService* bar = GetBar(window);
  ASSERT_NE(nullptr, bar);
  SnapshotRecorder recorder(bar);
  ASSERT_TRUE(bar->Query(bar->show_id(), 2'000'000, ""));
  EXPECT_TRUE(RowsOfKind(recorder.snapshots().back(),
                         CommandBarItemKind::kRemoteTab)
                  .empty());
  bar->Hide();
}

// In a Space paired with a Cloud Space the section also offers "Move to Cloud
// Space", through the existing Move flow. This build has no Move transport for
// the bar yet, so the row says so and opens nothing.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest,
                       MoveToCloudSpaceRowUsesTheExistingMoveFlow) {
  SetDevicesJson(RemoteDevicesJson());
  ASSERT_TRUE(SignInAndWaitForLink());
  const std::string space_id = CreateLocalSpace();
  ASSERT_FALSE(space_id.empty());
  BrowserWindowInterface* window = WindowOf(space_id);
  window->GetWindow()->Show();
  window->GetWindow()->Activate();
  ASSERT_TRUE(space_service()->BindProductSpaceForWindow(
      window, "product-space-1", "tab-sync-test-channel", 1));
  ASSERT_TRUE(base::test::RunUntil([&] { return !sync()->devices().empty(); }));

  ASSERT_TRUE(chrome::ExecuteCommand(window, IDC_NEW_TAB));
  CommandBarService* bar = GetBar(window);
  ASSERT_NE(nullptr, bar);
  SnapshotRecorder recorder(bar);
  ASSERT_TRUE(bar->Query(bar->show_id(), 2'000'000, ""));
  const CommandBarSnapshot& snapshot = recorder.snapshots().back();
  const auto moves = RowsOfKind(snapshot, CommandBarItemKind::kRemoteTabMove);
  ASSERT_EQ(1u, moves.size());
  EXPECT_EQ(kRemoteTitle, moves[0]->title);
  EXPECT_FALSE(moves[0]->enabled);
  EXPECT_EQ("MOVE_UNAVAILABLE", moves[0]->disabled_reason == command_bar::CommandBarDisabledReason::kMoveUnavailable ? "MOVE_UNAVAILABLE" : "other");

  TabStripModel* tabs = window->GetTabStripModel();
  const int before = tabs->count();
  EXPECT_EQ(command_bar::CommandBarErrorCode::kRowDisabled,
            bar->Execute(bar->show_id(), moves[0]->id).error);
  EXPECT_EQ(before, tabs->count());
  bar->Hide();
}

// Profiles: each profile gets a stable ID and is published; turning "Sync this
// profile" off takes it back; "Profiles on your account" lists the others and
// creates a local profile bound to one.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest, ProfilesArePublishedAndListed) {
  Profile* profile = GetProfile();
  PrefService* prefs = profile->GetPrefs();
  EXPECT_TRUE(prefs->GetBoolean(prefs::kCloudChromeProfileSyncEnabled));
  EXPECT_TRUE(prefs->GetString(prefs::kCloudChromeProfileSyncId).empty());

  const std::string other_id = NewProfileSyncId();
  // An index no icon has, as a tampered answer could carry.
  AddAccountProfile(other_id, "Work laptop", 1000);
  ASSERT_TRUE(SignInAndWaitForLink());

  // The profile got its ID once, and was published under it.
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !prefs->GetString(prefs::kCloudChromeProfileSyncId).empty() &&
           Count("PUT", "/api/sync/profiles/") >= 1;
  }));
  const std::string id = prefs->GetString(prefs::kCloudChromeProfileSyncId);
  EXPECT_TRUE(IsValidProfileSyncId(id));
  {
    const std::vector<Recorded> puts = Requests("PUT", "/api/sync/profiles/");
    EXPECT_EQ(std::string("Bearer ") + kInstallToken, puts.back().bearer);
    const std::optional<base::DictValue> body = ParseBody(puts.back());
    ASSERT_TRUE(body);
    bool found = false;
    for (const base::Value& entry : *body->FindList("profiles")) {
      const base::DictValue& dict = entry.GetDict();
      if (*dict.FindString("profileSyncId") == id) {
        found = true;
        EXPECT_FALSE(dict.FindString("name")->empty());
        EXPECT_EQ(false, *dict.FindBool("deleted"));
      }
    }
    EXPECT_TRUE(found);
  }

  // The account's other profile is on offer; this install's own is not.
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return !sync()->AvailableAccountProfiles().empty(); }));
  const std::vector<SyncedProfile> available = sync()->AvailableAccountProfiles();
  ASSERT_EQ(1u, available.size());
  EXPECT_EQ(other_id, available[0].profile_sync_id);
  EXPECT_EQ("Work laptop", available[0].name);

  // Turning "Show this profile on my other devices" off hides it, under the same ID. It is never a
  // deletion: that would end the profile's sync data for every install of the
  // account.
  prefs->SetBoolean(prefs::kCloudChromeProfileSyncEnabled, false);
  ASSERT_TRUE(base::test::RunUntil([&] {
    const std::vector<Recorded> puts = Requests("PUT", "/api/sync/profiles/");
    const std::optional<base::DictValue> body = ParseBody(puts.back());
    if (!body) {
      return false;
    }
    for (const base::Value& entry : *body->FindList("profiles")) {
      const base::DictValue& dict = entry.GetDict();
      if (*dict.FindString("profileSyncId") == id &&
          *dict.FindBool("hidden")) {
        return true;
      }
    }
    return false;
  }));
  EXPECT_EQ(id, prefs->GetString(prefs::kCloudChromeProfileSyncId));
  for (const Recorded& put : Requests("PUT", "/api/sync/profiles/")) {
    const std::optional<base::DictValue> body = ParseBody(put);
    ASSERT_TRUE(body);
    for (const base::Value& entry : *body->FindList("profiles")) {
      EXPECT_FALSE(*entry.GetDict().FindBool("deleted"));
    }
  }
  prefs->SetBoolean(prefs::kCloudChromeProfileSyncEnabled, true);
  ASSERT_TRUE(base::test::RunUntil([&] {
    const std::vector<Recorded> puts = Requests("PUT", "/api/sync/profiles/");
    const std::optional<base::DictValue> body = ParseBody(puts.back());
    if (!body) {
      return false;
    }
    for (const base::Value& entry : *body->FindList("profiles")) {
      const base::DictValue& dict = entry.GetDict();
      if (*dict.FindString("profileSyncId") == id &&
          !*dict.FindBool("hidden")) {
        return true;
      }
    }
    return false;
  }));

  // Choosing the account's profile creates a local one bound to its ID.
  base::test::TestFuture<bool> created;
  sync()->CreateProfileForSyncId(other_id, created.GetCallback());
  EXPECT_TRUE(created.Get());
  Profile* bound = nullptr;
  for (Profile* candidate :
       g_browser_process->profile_manager()->GetLoadedProfiles()) {
    if (candidate->GetPrefs()->GetString(
            prefs::kCloudChromeProfileSyncId) == other_id) {
      bound = candidate;
    }
  }
  ASSERT_NE(nullptr, bound);
  EXPECT_NE(profile, bound);
  {
    ProfileAttributesEntry* entry =
        g_browser_process->profile_manager()
            ->GetProfileAttributesStorage()
            .GetProfileAttributesWithPath(bound->GetPath());
    ASSERT_NE(nullptr, entry);
    EXPECT_TRUE(profiles::IsDefaultAvatarIconIndex(entry->GetAvatarIconIndex()));
  }
  EXPECT_TRUE(bound->GetPrefs()->GetBoolean(
      prefs::kCloudChromeProfileSyncEnabled));
  // Its sync engine is on the chosen profile's data from the start: the URL
  // uses that ID, its commands go there, and no random ID was made on the way
  // (which the server would have registered as a stray profile).
  syncer::SyncServiceImpl* bound_sync =
      SyncServiceFactory::GetAsSyncServiceImplForProfileForTesting(bound);
  ASSERT_NE(nullptr, bound_sync);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return bound_sync->GetSyncServiceUrlForDebugging().spec() ==
           launcher_.GetURL("/api/sync/" + other_id).spec();
  })) << bound_sync->GetSyncServiceUrlForDebugging().spec();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return CommandIds().contains(other_id); }));
  for (const std::string& command_id : CommandIds()) {
    EXPECT_TRUE(command_id == id || command_id == other_id) << command_id;
  }
  EXPECT_EQ(other_id, bound->GetPrefs()->GetString(
                          prefs::kCloudChromeProfileSyncId));
  for (const Recorded& put : Requests("PUT", "/api/sync/profiles/")) {
    const std::optional<base::DictValue> body = ParseBody(put);
    ASSERT_TRUE(body);
    for (const base::Value& entry : *body->FindList("profiles")) {
      const std::string& listed = *entry.GetDict().FindString("profileSyncId");
      EXPECT_TRUE(listed == id || listed == other_id) << listed;
    }
  }
  // It is no longer on offer, and an unknown ID creates nothing.
  EXPECT_TRUE(sync()->AvailableAccountProfiles().empty());
  base::test::TestFuture<bool> again;
  sync()->CreateProfileForSyncId(other_id, again.GetCallback());
  EXPECT_FALSE(again.Get());
  base::test::TestFuture<bool> unknown;
  sync()->CreateProfileForSyncId(NewProfileSyncId(), unknown.GetCallback());
  EXPECT_FALSE(unknown.Get());
}

// "Delete this profile's synced data": the account is asked to delete the
// profile (with this install's token, once), and only after it has said yes
// does this device stop syncing the profile.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest, DeletingAProfilesDataDeletesItOnTheAccountThenStopsSyncHere) {
  Profile* profile = GetProfile();
  PrefService* prefs = profile->GetPrefs();
  // Not signed in: nothing to delete from.
  {
    base::test::TestFuture<bool> refused;
    sync()->DeleteProfileData(profile, refused.GetCallback());
    EXPECT_FALSE(refused.Get());
  }
  ASSERT_TRUE(SignInAndWaitForLink());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !prefs->GetString(prefs::kCloudChromeProfileSyncId).empty() &&
           Count("PUT", "/api/sync/profiles/") >= 1;
  }));
  const std::string id = prefs->GetString(prefs::kCloudChromeProfileSyncId);
  prefs->SetBoolean(prefs::kCloudChromeTabSyncEnabled, true);
  syncer::SyncUserSettings* settings =
      SyncServiceFactory::GetForProfile(profile)->GetUserSettings();
  settings->SetSelectedType(syncer::UserSelectableType::kBookmarks, true);
  settings->SetSelectedType(syncer::UserSelectableType::kHistory, true);
  ASSERT_FALSE(settings->GetSelectedTypes().empty());

  base::test::TestFuture<bool> deleted;
  sync()->DeleteProfileData(profile, deleted.GetCallback());
  // A second request while one runs is refused.
  base::test::TestFuture<bool> second;
  sync()->DeleteProfileData(profile, second.GetCallback());
  EXPECT_FALSE(second.Get());
  EXPECT_TRUE(deleted.Get());
  const size_t puts_before_deletion =
      Requests("PUT", "/api/sync/profiles/").size();

  // One DELETE, to this profile's ID, with this install's token.
  const std::vector<Recorded> requests = Requests("DELETE", "/api/sync/");
  ASSERT_EQ(1u, requests.size());
  EXPECT_EQ("/api/sync/profiles/" + id + "/", requests[0].path);
  EXPECT_EQ(std::string("Bearer ") + kInstallToken, requests[0].bearer);
  // Nothing of this profile stays on or is published again: sync is off here,
  // the ID is forgotten, and the account lists a tombstone.
  EXPECT_FALSE(prefs->GetBoolean(prefs::kCloudChromeProfileSyncEnabled));
  EXPECT_FALSE(prefs->GetBoolean(prefs::kCloudChromeTabSyncEnabled));
  EXPECT_TRUE(prefs->GetString(prefs::kCloudChromeProfileSyncId).empty());
  EXPECT_TRUE(IsProfileSyncEnded(prefs, kSubject));
  // The profile's sync engine is stopped: the sync account source reports no
  // account, so nothing more is sent, not even for a new profile.
  syncer::SyncService* sync_service = SyncServiceFactory::GetForProfile(profile);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return sync_service->GetDisableReasons().Has(
        syncer::SyncService::DISABLE_REASON_NOT_SIGNED_IN);
  }));
  // Nothing more goes to the old ID (the engine was stopped).
  SpinFor(base::Milliseconds(500));
  const size_t old_id_requests =
      Requests("GET", "/api/sync/" + id + "/").size();
  ASSERT_TRUE(base::test::RunUntil([&] {
    for (const SyncedProfile& listed : sync()->account_profiles()) {
      if (listed.profile_sync_id == id) {
        return false;
      }
    }
    return true;
  }));
  EXPECT_TRUE(sync()->AvailableAccountProfiles().empty());
  // No upload says "deleted": that is only what the DELETE request does.
  SpinFor(base::Seconds(1));
  for (const Recorded& put : Requests("PUT", "/api/sync/profiles/")) {
    const std::optional<base::DictValue> body = ParseBody(put);
    ASSERT_TRUE(body);
    for (const base::Value& entry : *body->FindList("profiles")) {
      EXPECT_FALSE(*entry.GetDict().FindBool("deleted"));
    }
  }
  // Uploads after the deletion never name the old ID.
  const std::vector<Recorded> puts = Requests("PUT", "/api/sync/profiles/");
  for (size_t i = puts_before_deletion; i < puts.size(); ++i) {
    const std::optional<base::DictValue> body = ParseBody(puts[i]);
    ASSERT_TRUE(body);
    for (const base::Value& entry : *body->FindList("profiles")) {
      EXPECT_NE(id, *entry.GetDict().FindString("profileSyncId"));
    }
  }
  EXPECT_EQ(1u, Requests("DELETE", "/api/sync/").size());
  SpinFor(base::Seconds(1));
  EXPECT_EQ(old_id_requests, Requests("GET", "/api/sync/" + id + "/").size());

  // Turning sync on again starts a new profile: a new ID, never the old one.
  sync()->TurnProfileSyncBackOn(profile);
  EXPECT_FALSE(IsProfileSyncEnded(prefs, kSubject));
  EXPECT_TRUE(prefs->GetBoolean(prefs::kCloudChromeProfileSyncEnabled));
  EXPECT_TRUE(prefs->GetBoolean(prefs::kCloudChromeTabSyncEnabled));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !prefs->GetString(prefs::kCloudChromeProfileSyncId).empty();
  }));
  EXPECT_NE(id, prefs->GetString(prefs::kCloudChromeProfileSyncId));
  EXPECT_FALSE(sync_service->GetDisableReasons().Has(
      syncer::SyncService::DISABLE_REASON_NOT_SIGNED_IN));
  const std::string fresh = prefs->GetString(prefs::kCloudChromeProfileSyncId);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return CommandIds().contains(fresh); }));
  EXPECT_EQ(old_id_requests, Requests("GET", "/api/sync/" + id + "/").size());
}

// When the account does not say yes, nothing changes here: the profile keeps
// syncing under the same ID.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest, AFailedDeletionChangesNothingHere) {
  Profile* profile = GetProfile();
  PrefService* prefs = profile->GetPrefs();
  ASSERT_TRUE(SignInAndWaitForLink());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !prefs->GetString(prefs::kCloudChromeProfileSyncId).empty() &&
           Count("PUT", "/api/sync/profiles/") >= 1;
  }));
  const std::string id = prefs->GetString(prefs::kCloudChromeProfileSyncId);
  syncer::SyncUserSettings* settings =
      SyncServiceFactory::GetForProfile(profile)->GetUserSettings();
  settings->SetSelectedType(syncer::UserSelectableType::kBookmarks, true);
  for (int status : {500, 403, 401}) {
    delete_status_ = status;
    base::test::TestFuture<bool> deleted;
    sync()->DeleteProfileData(profile, deleted.GetCallback());
    EXPECT_FALSE(deleted.Get()) << status;
    EXPECT_TRUE(prefs->GetBoolean(prefs::kCloudChromeProfileSyncEnabled));
    EXPECT_EQ(id, prefs->GetString(prefs::kCloudChromeProfileSyncId));
    EXPECT_TRUE(settings->GetSelectedTypes().Has(
        syncer::UserSelectableType::kBookmarks));
  }
  EXPECT_EQ(3u, Requests("DELETE", "/api/sync/").size());
  delete_status_ = 200;
}

// A profile that another device deleted from the account stops syncing here at
// the next poll, and nothing else on this device is touched.
IN_PROC_BROWSER_TEST_F(CloudTabSyncBrowserTest, AProfileDeletedOnAnotherDeviceStopsSyncingHere) {
  Profile* profile = GetProfile();
  PrefService* prefs = profile->GetPrefs();
  ASSERT_TRUE(SignInAndWaitForLink());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !prefs->GetString(prefs::kCloudChromeProfileSyncId).empty() &&
           Count("PUT", "/api/sync/profiles/") >= 1;
  }));
  const std::string id = prefs->GetString(prefs::kCloudChromeProfileSyncId);
  syncer::SyncUserSettings* settings =
      SyncServiceFactory::GetForProfile(profile)->GetUserSettings();
  settings->SetSelectedType(syncer::UserSelectableType::kBookmarks, true);
  ASSERT_TRUE(settings->GetSelectedTypes().Has(
      syncer::UserSelectableType::kBookmarks));

  DeleteAccountProfile(id);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return prefs->GetString(prefs::kCloudChromeProfileSyncId).empty();
  }));
  EXPECT_FALSE(prefs->GetBoolean(prefs::kCloudChromeProfileSyncEnabled));
  EXPECT_TRUE(IsProfileSyncEnded(prefs, kSubject));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return SyncServiceFactory::GetForProfile(profile)->GetDisableReasons().Has(
        syncer::SyncService::DISABLE_REASON_NOT_SIGNED_IN);
  }));
  // This device did not ask the account to delete anything.
  EXPECT_TRUE(Requests("DELETE", "/api/sync/").empty());
}

}  // namespace
}  // namespace cloud_chrome::tab_sync
