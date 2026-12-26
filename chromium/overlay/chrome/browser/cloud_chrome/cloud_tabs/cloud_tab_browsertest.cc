// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/ref_counted_memory.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/synchronization/lock.h"
#include "base/test/run_until.h"
#include "base/test/test_future.h"
#include "base/thread_annotations.h"
#include "base/threading/thread_restrictions.h"
#include "base/test/test_future.h"
#include "build/build_config.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_sessions.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/views/cloud_chrome/cloud_tab_chip.h"
#include "chrome/browser/ui/views/tabs/tab/tab_accessibility.h"
#include "components/performance_manager/public/graph/page_node.h"
#include "components/performance_manager/public/performance_manager.h"
#include "ui/base/clipboard/test/clipboard_test_util.h"
#include "ui/base/clipboard/test/test_clipboard.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"
#include "ui/views/window/dialog_delegate.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ssl/chrome_security_state_util.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/omnibox/omnibox_view.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/location_bar/location_bar_view.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/security_state/core/security_state.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/browser/webui_config.h"
#include "content/public/browser/webui_config_map.h"
#include "content/public/common/url_constants.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/test_navigation_observer.h"
#include "content/public/test/scoped_web_ui_controller_factory_registration.h"
#include "net/dns/mock_host_resolver.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "ui/base/page_transition_types.h"
#include "ui/webui/untrusted_web_ui_controller.h"

namespace cloud_chrome::cloud_tabs {
namespace {

// Serves one empty page for every path, as the cloud tab's own source does.
class ProofUIConfig : public content::WebUIConfig {
 public:
  ProofUIConfig()
      : content::WebUIConfig(content::kChromeUIUntrustedScheme, "test-host") {}
  std::unique_ptr<content::WebUIController> CreateWebUIController(
      content::WebUI* web_ui,
      const GURL&) override {
    auto controller = std::make_unique<ui::UntrustedWebUIController>(web_ui);
    content::WebUIDataSource* source = content::WebUIDataSource::CreateAndAdd(
        web_ui->GetWebContents()->GetBrowserContext(),
        "chrome-untrusted://test-host/");
    source->SetRequestFilter(
        base::BindRepeating([](const std::string&) { return true; }),
        base::BindRepeating(
            [](const std::string&,
               content::WebUIDataSource::GotDataCallback callback) {
              std::move(callback).Run(
                  base::MakeRefCounted<base::RefCountedString>(
                      std::string("<!doctype html><body></body>")));
            }));
    return controller;
  }
};

// Writes each entry's address again at every commit, as CloudTabHelper does.
class Presenter : public content::WebContentsObserver {
 public:
  explicit Presenter(content::WebContents* contents)
      : content::WebContentsObserver(contents) {}

  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (!handle->HasCommitted() || !handle->IsInPrimaryMainFrame()) {
      return;
    }
    auto it = shown.find(handle->GetURL().GetRef());
    if (!handle->GetURL().SchemeIs("chrome-untrusted") || it == shown.end()) {
      return;
    }
    content::NavigationEntry* entry =
        web_contents()->GetController().GetLastCommittedEntry();
    entry->SetVirtualURL(it->second);
    web_contents()->NotifyNavigationStateChanged(content::INVALIDATE_TYPE_URL);
    ApplyTitle();
  }
  // A new document clears the title after the commit, so it is applied again.
  void DidStopLoading() override { ApplyTitle(); }
  void TitleWasSet(content::NavigationEntry*) override { ApplyTitle(); }

  void ApplyTitle() {
    content::NavigationEntry* entry =
        web_contents()->GetController().GetLastCommittedEntry();
    if (!entry || !entry->GetURL().SchemeIs("chrome-untrusted")) {
      return;
    }
    auto it = shown.find(entry->GetURL().GetRef());
    if (it == shown.end()) {
      return;
    }
    const std::u16string title = u"Title " + base::UTF8ToUTF16(it->first);
    if (entry->GetTitle() != title) {
      web_contents()->UpdateTitleForEntry(entry, title);
    }
  }

  std::map<std::string, GURL, std::less<>> shown;
};

// What the address bar and the tab would show, at each notification.
class VisibleRecorder : public content::WebContentsObserver {
 public:
  explicit VisibleRecorder(content::WebContents* contents)
      : content::WebContentsObserver(contents) {}

  void DidStartNavigation(content::NavigationHandle*) override {
    started.push_back(web_contents()->GetVisibleURL());
  }
  void DidFinishNavigation(content::NavigationHandle* handle) override {
    finished.push_back(web_contents()->GetVisibleURL());
    same_document.push_back(handle->IsSameDocument());
  }
  void DidStopLoading() override {
    stopped.push_back(web_contents()->GetVisibleURL());
  }

  std::vector<GURL> started;
  std::vector<GURL> finished;
  std::vector<GURL> stopped;
  std::vector<bool> same_document;
};

// The proof the same-tab presentation rests on (design 3.1): an internal page
// can carry a website's address as each history entry's virtual URL, through
// replace, same-document entries, back, forward and reload.
class CloudTabHistoryProofTest : public InProcessBrowserTest {
 protected:
  void SetUpOnMainThread() override {
    InProcessBrowserTest::SetUpOnMainThread();
    content::WebUIConfigMap::GetInstance().AddUntrustedWebUIConfig(
        std::make_unique<ProofUIConfig>());
    ASSERT_TRUE(embedded_test_server()->Start());
  }

  std::unique_ptr<Presenter> presenter_;

  content::WebContents* contents() {
    return browser()->tab_strip_model()->GetActiveWebContents();
  }

  std::u16string OmniboxText() {
    return BrowserView::GetBrowserViewForBrowser(browser())
        ->GetLocationBarView()
        ->GetOmniboxView()
        ->GetText();
  }

  void LoadEntry(int number, const GURL& shown, bool replace) {
    presenter_->shown[base::NumberToString(number)] = shown;
    content::NavigationController::LoadURLParams params(
        GURL("chrome-untrusted://test-host/title1.html#" +
             base::NumberToString(number)));
    params.transition_type = ui::PAGE_TRANSITION_TYPED;
    params.should_replace_current_entry = replace;
    contents()->GetController().LoadURLWithParams(params);
    content::NavigationEntry* pending =
        contents()->GetController().GetPendingEntry();
    ASSERT_TRUE(pending);
    pending->SetVirtualURL(shown);
    contents()->NotifyNavigationStateChanged(content::INVALIDATE_TYPE_URL);
    EXPECT_EQ(shown, contents()->GetVisibleURL());
    ASSERT_TRUE(content::WaitForLoadStop(contents()));
    EXPECT_EQ(
        shown,
        contents()->GetController().GetLastCommittedEntry()->GetVirtualURL());
  }

  void ExpectShown(const GURL& shown,
                   int number,
                   const base::Location& from = FROM_HERE) {
    SCOPED_TRACE(from.ToString());
    EXPECT_EQ(shown, contents()->GetVisibleURL());
    EXPECT_EQ(shown, contents()->GetLastCommittedURL());
    EXPECT_EQ(std::string::npos,
              base::UTF16ToUTF8(OmniboxText()).find("test-host"))
        << OmniboxText();
    EXPECT_EQ(u"Title " + base::NumberToString16(number),
              contents()->GetTitle());
  }
};

IN_PROC_BROWSER_TEST_F(CloudTabHistoryProofTest, VirtualUrlThroughHistory) {
  const GURL z = embedded_test_server()->GetURL("/title2.html");
  const GURL local_a = embedded_test_server()->GetURL("/title3.html");
  const GURL a("https://cloud.example/a");
  const GURL b("https://cloud.example/b");
  const GURL c("https://cloud.example/c");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), z));
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), local_a));
  content::NavigationController& controller = contents()->GetController();
  const int entries = controller.GetEntryCount();

  presenter_ = std::make_unique<Presenter>(contents());
  VisibleRecorder recorder(contents());
  // The move replaces the local entry.
  LoadEntry(1, a, /*replace=*/true);
  EXPECT_EQ(entries, controller.GetEntryCount());
  ExpectShown(a, 1);
  // Cloud navigations add browser-initiated same-document entries.
  LoadEntry(2, b, false);
  LoadEntry(3, c, false);
  EXPECT_EQ(entries + 2, controller.GetEntryCount());
  ASSERT_EQ(3u, recorder.same_document.size());
  EXPECT_TRUE(recorder.same_document[1]);
  EXPECT_TRUE(recorder.same_document[2]);
  ExpectShown(c, 3);

  auto go = [&](int offset) {
    controller.GoToOffset(offset);
    ASSERT_TRUE(content::WaitForLoadStop(contents()));
  };
  ASSERT_TRUE(chrome::CanGoBack(browser()));
  go(-1);
  ExpectShown(b, 2);
  go(-1);
  ExpectShown(a, 1);
  EXPECT_TRUE(recorder.same_document.back());
  go(-1);
  // Past the move: the earlier local page.
  EXPECT_EQ(z, contents()->GetVisibleURL());
  go(1);
  ExpectShown(a, 1);
  go(2);
  ExpectShown(c, 3);

  chrome::Reload(browser(), ui::mojom::WindowOpenDisposition::kCurrentTab);
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_EQ(c, contents()->GetVisibleURL());
  EXPECT_EQ(c, controller.GetLastCommittedEntry()->GetVirtualURL());
  // After a reload the earlier entries belong to the old document.
  go(-1);
  EXPECT_EQ(b, contents()->GetVisibleURL());

  // No notification after the URL was set ever showed the internal address.
  for (const GURL& url : recorder.finished) {
    EXPECT_FALSE(url.SchemeIs("chrome-untrusted")) << url;
  }
  for (const GURL& url : recorder.stopped) {
    EXPECT_FALSE(url.SchemeIs("chrome-untrusted")) << url;
  }
  presenter_.reset();
}

// A launcher and a worker in one test server. The worker keeps one page with a
// history, as the real one reports it; it has no viewer socket.
class CloudTabBrowserTest : public InProcessBrowserTest {
 protected:
  struct Entry {
    int id;
    std::string url;
  };

  void SetUpCommandLine(base::CommandLine* command_line) override {
    cloud_.RegisterRequestHandler(base::BindRepeating(
        &CloudTabBrowserTest::Serve, base::Unretained(this)));
    ASSERT_TRUE(cloud_.InitializeAndListen());
    command_line->AppendSwitchASCII(
        "cloudchromium-launcher-origin-for-testing",
        cloud_.base_url().GetWithEmptyPath().spec());
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }

  void SetUpOnMainThread() override {
    cloud_.StartAcceptingConnections();
    InProcessBrowserTest::SetUpOnMainThread();
    ASSERT_TRUE(embedded_test_server()->Start());
  }

  // Test server thread.
  std::unique_ptr<net::test_server::HttpResponse> Serve(
      const net::test_server::HttpRequest& request) {
    auto response = std::make_unique<net::test_server::BasicHttpResponse>();
    response->set_content_type("application/json");
    const std::string path = request.relative_url;
    base::DictValue body =
        base::JSONReader::ReadDict(request.content, base::JSON_PARSE_RFC)
            .value_or(base::DictValue());
    base::AutoLock lock(lock_);
    if (path == "/api/installs/") {
      response->set_code(net::HTTP_CREATED);
      response->set_content(
          "{\"installId\":\"0b6f7c1e-8f3a-4a7e-9a52-3c1d2b4e5f60\","
          "\"installToken\":\"cci_abcdefghijklmnopqrstuvwxyzABCDEFGHIJ\"}");
    } else if (path == "/api/sandbox/" && starting_) {
      response->set_content(
          "{\"state\":\"starting\",\"phase\":\"worker\","
          "\"retryAfterSeconds\":1}");
    } else if (path == "/api/sandbox/") {
      asleep_ = false;
      response->set_content(
          "{\"state\":\"running\",\"workerOrigin\":\"http://127.0.0.1:" +
          base::NumberToString(cloud_.port()) +
          "\",\"nativeBridgeToken\":\"bridge-token-0123456789abcdefghijklmnop"
          "\",\"subjectId\":\"s\"}");
    } else if (path == "/product/spaces") {
      response->set_content(
          "[{\"id\":\"manual-space\",\"isDefault\":true,"
          "\"location\":\"cloud\",\"runtimeGeneration\":1,\"lease\":{"
          "\"holder\":\"" +
          holder_ + "\",\"epoch\":1,\"heldByYou\":" +
          (holder_ == "human" ? "true" : "false") + ",\"expiresAtMs\":" +
          (lease_expired_ ? "1" : "9999999999999") + "}}]");
    } else if (path == "/product/control") {
      // As the real worker: a takeover names the lease it replaces.
      if (body.FindInt("expectedEpoch") == 1 &&
          body.FindInt("expectedRuntimeGeneration") == 1) {
        lease_expired_ = false;
        response->set_content("{}");
      } else {
        response->set_code(net::HTTP_BAD_REQUEST);
        response->set_content("{\"errorCode\":\"INVALID_ARGUMENT\"}");
      }
    } else if (asleep_) {
      response->set_code(net::HTTP_BAD_GATEWAY);
      response->set_content_type("text/html");
      response->set_content("<h1>Sandbox is not running</h1>");
    } else if (path == "/product/runtime") {
      response->set_content("{}");
    } else if (path == "/viewer/session") {
      methods_.push_back("page.stream");
      response->set_code(net::HTTP_CREATED);
      response->set_content("{\"ticket\":\"" + std::string(43, 't') + "\"}");
    } else {
      Command(body, *response);
      const std::string* method = body.FindString("method");
      if (method && *method == "pages.create" && slow_create_) {
        auto slow = std::make_unique<net::test_server::DelayedHttpResponse>(
            base::Seconds(1));
        slow->set_content_type("application/json");
        slow->set_content(response->content());
        return slow;
      }
    }
    return response;
  }

  void Command(const base::DictValue& body,
               net::test_server::BasicHttpResponse& response)
      EXCLUSIVE_LOCKS_REQUIRED(lock_) {
    const std::string* method = body.FindString("method");
    const std::string* request_id = body.FindString("requestId");
    const base::DictValue* params = body.FindDict("params");
    if (!method || !request_id || !params) {
      response.set_code(net::HTTP_NOT_FOUND);
      return;
    }
    methods_.push_back(*method);
    const std::string* page_id = body.FindString("pageId");
    if (page_id && *page_id == gone_page_) {
      response.set_code(net::HTTP_BAD_REQUEST);
      response.set_content(
          "{\"status\":\"rejected\",\"errorCode\":\"INVALID_ARGUMENT\"}");
      return;
    }
    base::DictValue result;
    if (*method == "pages.create") {
      history_ = {{next_id_++, *params->FindString("url")}};
      index_ = 0;
      base::DictValue page;
      page.Set("pageId", "page-" + base::NumberToString(++pages_));
      result.Set("page", std::move(page));
    } else if (*method == "page.viewer_state") {
      base::ListValue entries;
      for (const Entry& entry : history_) {
        base::DictValue value;
        value.Set("id", entry.id);
        value.Set("url", entry.url);
        value.Set("title",
                  base::StrCat({"Cloud ", GURL(entry.url).path().substr(1)}));
        entries.Append(std::move(value));
      }
      base::DictValue history;
      history.Set("index", index_);
      history.Set("entries", std::move(entries));
      result.Set("history", std::move(history));
      result.Set("url",
                 document_url_.empty() ? history_[index_].url : document_url_);
      result.Set("documentGeneration", generation_);
      result.Set("stateRevision", revision_);
      result.Set("viewerProtocol", protocol_);
      result.Set("downloads", downloads_);
      if (!dialog_.empty()) {
        result.Set("dialog", dialog_.Clone());
      }
      result.Set("opened", opened_.Clone());
      if (const base::ListValue* acks = params->FindList("ackOpenIds")) {
        opened_.EraseIf([&](const base::Value& open) {
          return std::ranges::contains(*acks,
                                       *open.GetDict().Find("openId"));
        });
      }
    } else if (*method == "page.viewer_input") {
      for (const base::Value& event : *params->FindList("events")) {
        inputs_.push_back(event.GetDict().Clone());
      }
    } else if (*method == "page.viewer_dialog") {
      answers_.push_back(params->Clone());
      dialog_.clear();
      ++revision_;
    } else if (*method == "page.viewer_clipboard") {
      // In its place among the input.
      inputs_.push_back(base::DictValue().Set("type", "copy"));
      result.Set("text", "copied in the cloud");
    } else if (*method == "page.close") {
      const std::string* page = body.FindString("pageId");
      closed_.push_back(page ? *page : std::string());
    } else if (*method == "page.viewer_navigate") {
      const std::string* action = params->FindString("action");
      actions_.push_back(*action);
      if (*action == "goto") {
        history_.resize(index_ + 1);
        history_.push_back({next_id_++, *params->FindString("url")});
        ++index_;
        ++revision_;
        ++generation_;
      }
      if (*action == "entry" && ask_before_leaving_) {
        dialog_ = base::DictValue()
                      .Set("dialogId", "leave")
                      .Set("kind", "beforeunload")
                      .Set("message", "");
        ++revision_;
      } else if (*action == "entry") {
        const int id = params->FindInt("entryId").value_or(0);
        for (size_t i = 0; i < history_.size(); ++i) {
          if (history_[i].id == id) {
            index_ = i;
          }
        }
        ++revision_;
        ++generation_;
      }
    } else if (*method != "page.goto" && *method != "page.viewer_resize") {
      // As the real worker, which knows no other of these methods.
      response.set_code(net::HTTP_BAD_REQUEST);
      response.set_content("{\"errorCode\":\"INVALID_ARGUMENT\"}");
      return;
    }
    base::DictValue receipt;
    receipt.Set("requestId", *request_id);
    receipt.Set("status", "applied");
    receipt.Set("result", std::move(result));
    response.set_content(base::WriteJson(receipt).value());
  }

  // The cloud page follows a link.
  void CloudNavigates(const GURL& url) {
    base::AutoLock lock(lock_);
    history_.resize(index_ + 1);
    history_.push_back({next_id_++, url.spec()});
    ++index_;
    ++revision_;
    ++generation_;
  }

  // The cloud page goes back by itself (history.back()).
  void CloudGoesBack() {
    base::AutoLock lock(lock_);
    --index_;
    ++revision_;
    ++generation_;
  }

  std::vector<std::string> Actions() {
    base::AutoLock lock(lock_);
    return actions_;
  }

  int CloudIndex() {
    base::AutoLock lock(lock_);
    return index_;
  }

  int Count(const std::string& method) {
    base::AutoLock lock(lock_);
    return std::ranges::count(methods_, method);
  }

  content::WebContents* contents() {
    return browser()->tab_strip_model()->GetActiveWebContents();
  }

  CloudTabService* service() {
    return CloudTabServiceFactory::GetForProfile(browser()->GetProfile());
  }

  // Returns the move's error.
  std::string Move() {
    base::test::TestFuture<const std::string&> moved;
    service()->MoveTab(contents(), moved.GetCallback());
    return moved.Get();
  }

  bool Shows(const GURL& url, const std::u16string& title) {
    return base::test::RunUntil([&] {
      return contents()->GetVisibleURL() == url &&
             contents()->GetTitle() == title;
    });
  }

  GURL Internal() {
    return contents()->GetController().GetLastCommittedEntry()->GetURL();
  }

  std::u16string OmniboxText() {
    return BrowserView::GetBrowserViewForBrowser(browser())
        ->GetLocationBarView()
        ->GetOmniboxView()
        ->GetText();
  }

  base::Lock lock_;
  std::vector<Entry> history_ GUARDED_BY(lock_);
  int index_ GUARDED_BY(lock_) = 0;
  int next_id_ GUARDED_BY(lock_) = 100;
  int revision_ GUARDED_BY(lock_) = 1;
  int generation_ GUARDED_BY(lock_) = 0;
  int protocol_ GUARDED_BY(lock_) = 2;
  std::string holder_ GUARDED_BY(lock_) = "human";
  bool lease_expired_ GUARDED_BY(lock_) = false;
  bool asleep_ GUARDED_BY(lock_) = false;
  bool starting_ GUARDED_BY(lock_) = false;
  bool slow_create_ GUARDED_BY(lock_) = false;
  // The document's address while it lags behind the history.
  std::string document_url_ GUARDED_BY(lock_);
  std::vector<std::string> methods_ GUARDED_BY(lock_);
  std::vector<std::string> actions_ GUARDED_BY(lock_);
  int pages_ GUARDED_BY(lock_) = 0;
  int downloads_ GUARDED_BY(lock_) = 0;
  std::string gone_page_ GUARDED_BY(lock_);
  bool ask_before_leaving_ GUARDED_BY(lock_) = false;
  base::DictValue dialog_ GUARDED_BY(lock_);
  base::ListValue opened_ GUARDED_BY(lock_);
  std::vector<base::DictValue> inputs_ GUARDED_BY(lock_);
  std::vector<base::DictValue> answers_ GUARDED_BY(lock_);
  std::vector<std::string> closed_ GUARDED_BY(lock_);
  net::EmbeddedTestServer cloud_;
};

IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest, MovesATabAndKeepsItsHistory) {
  const GURL before = embedded_test_server()->GetURL("/title2.html");
  const GURL a = embedded_test_server()->GetURL("/title3.html");
  const GURL b = embedded_test_server()->GetURL("/b");
  const GURL c = embedded_test_server()->GetURL("/c");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), before));
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), a));
  content::NavigationController& controller = contents()->GetController();
  const int entries = controller.GetEntryCount();
  const int tabs = browser()->tab_strip_model()->count();

  ASSERT_EQ("", Move());
  auto* helper = CloudTabHelper::FromWebContents(contents());
  ASSERT_TRUE(helper->showing_cloud());
  // The same tab and the same place in history, under the website's address.
  EXPECT_EQ(tabs, browser()->tab_strip_model()->count());
  EXPECT_EQ(entries, controller.GetEntryCount());
  ASSERT_TRUE(Shows(a, u"Cloud title3.html"));
  EXPECT_EQ("chrome-untrusted", Internal().scheme());
  EXPECT_EQ(std::string::npos,
            base::UTF16ToUTF8(OmniboxText()).find("cloud-tab"));
  EXPECT_NE(security_state::SECURE,
            chrome_security_state::GetSecurityLevel(contents()));
  // The drawing page is connected and asks for a picture.
  ASSERT_TRUE(base::test::RunUntil([&] { return Count("page.stream") > 0; }));

  CloudNavigates(b);
  ASSERT_TRUE(Shows(b, u"Cloud b"));
  CloudNavigates(c);
  ASSERT_TRUE(Shows(c, u"Cloud c"));
  EXPECT_EQ(entries + 2, controller.GetEntryCount());
  EXPECT_TRUE(Actions().empty());

  // Back and forward are the browser's own, and the cloud follows.
  chrome::GoBack(browser(), ui::mojom::WindowOpenDisposition::kCurrentTab);
  ASSERT_TRUE(Shows(b, u"Cloud b"));
  ASSERT_TRUE(base::test::RunUntil([&] { return CloudIndex() == 1; }));
  chrome::GoForward(browser(), ui::mojom::WindowOpenDisposition::kCurrentTab);
  ASSERT_TRUE(Shows(c, u"Cloud c"));
  ASSERT_TRUE(base::test::RunUntil([&] { return CloudIndex() == 2; }));
  EXPECT_EQ((std::vector<std::string>{"entry", "entry"}), Actions());

  // The page goes back by itself: the tab moves, and says nothing back.
  CloudGoesBack();
  ASSERT_TRUE(Shows(b, u"Cloud b"));
  EXPECT_TRUE(controller.CanGoForward());
  EXPECT_EQ(2u, Actions().size());

  chrome::Reload(browser(), ui::mojom::WindowOpenDisposition::kCurrentTab);
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  ASSERT_TRUE(base::test::RunUntil([&] { return Actions().size() == 3; }));
  EXPECT_EQ("reload", Actions().back());
  ASSERT_TRUE(Shows(b, u"Cloud b"));

  // Back past the move: the earlier page, on this computer.
  controller.GoToOffset(-2);
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_EQ(before, contents()->GetVisibleURL());
  EXPECT_FALSE(helper->showing_cloud());
  controller.GoToOffset(1);
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  ASSERT_TRUE(Shows(a, u"Cloud title3.html"));
  EXPECT_TRUE(helper->showing_cloud());
  ASSERT_TRUE(base::test::RunUntil([&] { return CloudIndex() == 0; }));
  EXPECT_EQ(1, Count("pages.create"));
}

IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest, AnOldWorkerLeavesTheTabAlone) {
  {
    base::AutoLock lock(lock_);
    protocol_ = 1;
  }
  const GURL a = embedded_test_server()->GetURL("/title2.html");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), a));
  EXPECT_EQ("Your cloud browser needs an update.", Move());
  EXPECT_EQ(a, contents()->GetLastCommittedURL());
  EXPECT_EQ(a, contents()->GetController().GetLastCommittedEntry()->GetURL());
  ASSERT_TRUE(base::test::RunUntil([&] { return Count("page.close") == 1; }));
}

IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest, AnAgentInControlStopsTheMove) {
  {
    base::AutoLock lock(lock_);
    holder_ = "agent";
  }
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title2.html")));
  EXPECT_EQ("An agent is using your cloud browser. Try again when it finishes.",
            Move());
  EXPECT_EQ(0, Count("pages.create"));
}

IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest, CancellingKeepsTheLocalPage) {
  const GURL a = embedded_test_server()->GetURL("/title2.html");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), a));
  base::test::TestFuture<const std::string&> moved;
  service()->MoveTab(contents(), moved.GetCallback());
  service()->CancelMove(contents());
  EXPECT_EQ("The move was cancelled.", moved.Get());
  EXPECT_EQ(a, contents()->GetController().GetLastCommittedEntry()->GetURL());
}

IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest, AnAddressNobodyMovedShowsNothing) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), GURL("chrome-untrusted://cloud-tab/"
                      "0b6f7c1e-8f3a-4a7e-9a52-3c1d2b4e5f60#1")));
  EXPECT_EQ("This cloud tab is not available.",
            content::EvalJs(contents(), R"(new Promise(resolve => {
              const card = document.querySelector('#card');
              const text = document.querySelector('#card-text');
              const check = () => card.hidden ? setTimeout(check, 50)
                                              : resolve(text.textContent);
              check();
            }))",
                            content::EXECUTE_SCRIPT_DEFAULT_OPTIONS,
                            /*world_id=*/1));
  EXPECT_EQ(0, Count("page.viewer_state"));
}

// The text of the drawing page's card once it shows one.
std::string WaitForCard(content::WebContents* contents) {
  return content::EvalJs(contents, R"(new Promise(resolve => {
        const card = document.querySelector('#card');
        const text = document.querySelector('#card-text');
        const check = () => card.hidden ? setTimeout(check, 50)
                                        : resolve(text.textContent);
        check();
      }))",
                         content::EXECUTE_SCRIPT_DEFAULT_OPTIONS,
                         /*world_id=*/1)
      .ExtractString();
}

IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest, TakesOverAnExpiredLease) {
  {
    base::AutoLock lock(lock_);
    lease_expired_ = true;
  }
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title2.html")));
  EXPECT_EQ("", Move());
}

IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest, WakesASandboxThatFellAsleep) {
  const GURL a = embedded_test_server()->GetURL("/title2.html");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title3.html")));
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), a));
  ASSERT_EQ("", Move());
  // Leaves the cloud, and the sandbox stops meanwhile.
  content::TestNavigationObserver back(contents());
  contents()->GetController().GoBack();
  back.Wait();
  {
    base::AutoLock lock(lock_);
    asleep_ = true;
  }
  EXPECT_EQ("", Move());
  // The first move's page cannot be reached any more and is closed.
  EXPECT_TRUE(base::test::RunUntil([&] { return Count("page.close") == 1; }));
  EXPECT_EQ(2, Count("pages.create"));
}

IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest,
                       ClosingTheTabWhileMovingClosesTheCloudPage) {
  {
    base::AutoLock lock(lock_);
    slow_create_ = true;
  }
  ASSERT_TRUE(ui_test_utils::NavigateToURLWithDisposition(
      browser(), embedded_test_server()->GetURL("/title2.html"),
      ui::mojom::WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP));
  service()->MoveTab(contents(), base::DoNothing());
  ASSERT_TRUE(base::test::RunUntil([&] { return Count("pages.create") == 1; }));
  browser()->tab_strip_model()->CloseWebContentsAt(
      browser()->tab_strip_model()->active_index(), TabCloseTypes::CLOSE_NONE);
  EXPECT_TRUE(base::test::RunUntil([&] { return Count("page.close") == 1; }));
}

// The picture of a page without a showable address must not stay under the
// address of the website before it.
IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest,
                       APageWithoutAnAddressIsNotShownUnderTheLastOne) {
  const GURL a = embedded_test_server()->GetURL("/title2.html");
  const GURL b = embedded_test_server()->GetURL("/b");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), a));
  ASSERT_EQ("", Move());
  CloudNavigates(GURL("about:blank"));
  EXPECT_EQ("This page cannot be shown in a cloud tab.",
            WaitForCard(contents()));
  EXPECT_EQ(a, contents()->GetVisibleURL());
  CloudNavigates(b);
  ASSERT_TRUE(Shows(b, u"Cloud b"));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(contents(), "document.querySelector('#card').hidden",
                           content::EXECUTE_SCRIPT_DEFAULT_OPTIONS,
                           /*world_id=*/1)
        .ExtractBool();
  }));
}

// The history already names the next site while the document is the last one's.
IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest,
                       TheAddressWaitsForTheDocumentToFollow) {
  const GURL a = embedded_test_server()->GetURL("/title2.html");
  const GURL other("https://other.example/x");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), a));
  ASSERT_EQ("", Move());
  {
    base::AutoLock lock(lock_);
    document_url_ = a.spec();
  }
  CloudNavigates(other);
  const int polls = Count("page.viewer_state");
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Count("page.viewer_state") > polls + 2; }));
  EXPECT_EQ(a, contents()->GetVisibleURL());
  {
    base::AutoLock lock(lock_);
    document_url_.clear();
  }
  EXPECT_TRUE(Shows(other, u"Cloud x"));
}

IN_PROC_BROWSER_TEST_F(CloudTabBrowserTest, WebPagesCannotReachACloudTab) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title2.html")));
  ASSERT_EQ("", Move());
  const std::string address = Internal().spec();
  content::WebContents* cloud = contents();
  ASSERT_TRUE(base::test::RunUntil([&] { return Count("page.stream") > 0; }));

  const GURL web = embedded_test_server()->GetURL("/title3.html");
  ASSERT_TRUE(ui_test_utils::NavigateToURLWithDisposition(
      browser(), web, ui::mojom::WindowOpenDisposition::kNewForegroundTab,
      ui_test_utils::BROWSER_TEST_WAIT_FOR_LOAD_STOP));
  ASSERT_NE(cloud, contents());
  const int streams = Count("page.stream");

  EXPECT_EQ("refused",
            content::EvalJs(
                contents(),
                content::JsReplace(
                    "fetch($1).then(() => 'read', () => 'refused')", address)));
  EXPECT_TRUE(content::ExecJs(contents(), content::JsReplace(R"(
      const frame = document.createElement('iframe');
      frame.src = $1;
      document.body.append(frame);)",
                                                             address)));
  EXPECT_TRUE(content::WaitForLoadStop(contents()));
  if (content::RenderFrameHost* frame =
          content::ChildFrameAt(contents()->GetPrimaryMainFrame(), 0)) {
    EXPECT_FALSE(frame->GetLastCommittedURL().SchemeIs("chrome-untrusted") &&
                 !frame->IsErrorDocument());
  }
  EXPECT_TRUE(content::ExecJs(
      contents(), content::JsReplace("location.href = $1;", address)));
  EXPECT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_FALSE(
      contents()->GetPrimaryMainFrame()->GetLastCommittedURL().SchemeIs(
          "chrome-untrusted"));

  // Even typed by the person, another tab's address connects to nothing.
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL(address)));
  EXPECT_EQ("This cloud tab is not available.", WaitForCard(contents()));
  EXPECT_EQ(streams, Count("page.stream"));
  EXPECT_TRUE(CloudTabHelper::FromWebContents(cloud)->showing_cloud());
}

// Until the drawing page has the click, not until the cloud does. A simulated
// key would otherwise reach the drawing page first.
void ClickAndWaitForAck(content::WebContents* contents,
                        const gfx::Point& point) {
  content::InputEventAckWaiter ack(
      contents->GetPrimaryMainFrame()->GetRenderWidgetHost(),
      blink::WebInputEvent::Type::kMouseUp);
  content::SimulateMouseClickAt(
      contents, 0, blink::WebMouseEvent::Button::kLeft, point);
  ack.Wait();
}

security_state::SecurityLevel GetSecurityLevelFor(
    content::WebContents* contents) {
  return security_state::GetSecurityLevel(
      *chrome_security_state::GetVisibleSecurityState(contents));
}

// The move and the tab afterwards, as the person meets them.
class CloudTabJourneyTest : public CloudTabBrowserTest {
 protected:
  void SetUpOnMainThread() override {
    CloudTabBrowserTest::SetUpOnMainThread();
    ui::TestClipboard::CreateForCurrentThread();
  }

  void TearDownOnMainThread() override {
    CloudTabHelper::timing() = CloudTabHelper::Timing();
    CloudTabService::release_delay() = base::Seconds(60);
    ui::Clipboard::DestroyClipboardForCurrentThread();
    CloudTabBrowserTest::TearDownOnMainThread();
  }

  GURL Site(const std::string& path = "/title2.html") {
    return embedded_test_server()->GetURL(path);
  }
  CloudTabHelper* helper() {
    return CloudTabHelper::FromWebContents(contents());
  }
  CloudTabChip* chip() {
    return CloudTabChip::From(*browser()->tab_strip_model()->GetActiveTab());
  }
  std::u16string Chip() { return chip()->text_for_testing(); }

  // Moves a fresh page and waits until the drawing page takes input.
  void MoveSite() {
    ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), Site()));
    ASSERT_EQ("", Move());
    AwaitLive();
  }
  void AwaitLive() {
    ASSERT_TRUE(base::test::RunUntil([&] { return Count("page.stream") > 0; }));
    ASSERT_TRUE(base::test::RunUntil([&] {
      return content::EvalJs(contents(),
                             "!!document.querySelector('#keys') && "
                             "document.querySelector('#card').hidden",
                             content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, 1)
          .ExtractBool();
    }));
    // The picture is what is clicked; the fake cloud sends none.
    ASSERT_TRUE(content::ExecJs(
        contents(), "document.querySelector('#surface').hidden = false",
        content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, 1));
    content::WaitForCopyableViewInWebContents(contents());
  }

  std::vector<std::string> Inputs() {
    base::AutoLock lock(lock_);
    std::vector<std::string> result;
    for (const base::DictValue& input : inputs_) {
      std::string text = *input.FindString("type");
      for (const char* key : {"action", "button", "key", "text"}) {
        if (const std::string* value = input.FindString(key)) {
          text += " " + *value;
        }
      }
      result.push_back(text);
    }
    return result;
  }
  bool Sent(const std::string& input) {
    return base::test::RunUntil(
        [&] { return std::ranges::contains(Inputs(), input); });
  }
  std::vector<std::string> Closed() {
    base::AutoLock lock(lock_);
    return closed_;
  }
  void Open(const std::string& id, const GURL& url) {
    base::AutoLock lock(lock_);
    opened_.Append(base::DictValue()
                       .Set("openId", id)
                       .Set("pageId", "page-" + id)
                       .Set("url", url.spec())
                       .Set("foreground", true));
    ++revision_;
  }
  void ClickPage() {
    content::SimulateMouseClickAt(contents(), 0,
                                  blink::WebMouseEvent::Button::kLeft,
                                  gfx::Point(60, 60));
  }
};

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, AsksBeforeTypedTextIsLeftBehind) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), Site()));
  ASSERT_TRUE(content::ExecJs(
      contents(),
      "const i = document.createElement('input'); document.body.prepend(i);"
      "i.focus();"));
  content::SimulateKeyPress(contents(), ui::DomKey::FromCharacter('a'),
                            ui::DomCode::US_A, ui::VKEY_A, false, false, false,
                            false);
  ASSERT_TRUE(base::test::RunUntil([&] {
    auto page = performance_manager::PerformanceManager::
        GetPrimaryPageNodeForWebContents(contents());
    return page && page->HadUserEdits();
  }));

  base::test::TestFuture<const std::string&> stayed;
  service()->MoveTab(contents(), stayed.GetCallback());
  EXPECT_EQ(CloudTabHelper::State::kAsking, helper()->state());
  ASSERT_TRUE(chip()->dialog_for_testing());
  EXPECT_EQ(static_cast<int>(ui::mojom::DialogButton::kCancel),
            chip()->dialog_for_testing()->widget_delegate()->AsDialogDelegate()
                ->GetDefaultDialogButton());
  chip()->dialog_for_testing()->widget_delegate()->AsDialogDelegate()
      ->CancelDialog();
  EXPECT_EQ("The move was cancelled.", stayed.Get());
  EXPECT_EQ(CloudTabHelper::State::kLocal, helper()->state());
  EXPECT_EQ(0, Count("pages.create"));

  base::test::TestFuture<const std::string&> moved;
  service()->MoveTab(contents(), moved.GetCallback());
  ASSERT_TRUE(chip()->dialog_for_testing());
  chip()->dialog_for_testing()->widget_delegate()->AsDialogDelegate()
      ->AcceptDialog();
  EXPECT_EQ("", moved.Get());
  EXPECT_TRUE(helper()->showing_cloud());
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, TheChipCancelsAndRetries) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), Site()));
  {
    base::AutoLock lock(lock_);
    slow_create_ = true;
  }
  service()->MoveTab(contents(), base::DoNothing());
  EXPECT_EQ(u"Opening in cloud…", Chip());
  CloudTabChip::Activate(browser());
  EXPECT_EQ(CloudTabHelper::State::kLocal, helper()->state());
  EXPECT_EQ(u"", Chip());

  {
    base::AutoLock lock(lock_);
    slow_create_ = false;
    holder_ = "agent";
  }
  // The session is made ready by the next command after a refusal.
  CloudSessions::Get(kHostedMachineId, browser()->GetProfile())->Reset();
  EXPECT_NE("", Move());
  EXPECT_EQ(u"Try again", Chip());
  EXPECT_TRUE(chip()->bubble_for_testing());
  // Browsing on clears it.
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), Site("/title3.html")));
  EXPECT_EQ(u"", Chip());

  EXPECT_NE("", Move());
  {
    base::AutoLock lock(lock_);
    holder_ = "human";
  }
  CloudTabChip::Activate(browser());
  EXPECT_TRUE(base::test::RunUntil([&] { return Chip() == u"Cloud"; }));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, BringsTheTabBack) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), Site("/title1.html")));
  MoveSite();
  EXPECT_EQ(u"Cloud", Chip());
  const GURL b = Site("/title3.html");
  CloudNavigates(b);
  ASSERT_TRUE(Shows(b, u"Cloud title3.html"));
  content::NavigationController& controller = contents()->GetController();
  const int entries = controller.GetEntryCount();

  content::TestNavigationObserver loaded(contents());
  helper()->BringBack();
  loaded.Wait();
  EXPECT_TRUE(base::test::RunUntil([&] { return Closed().size() == 1; }));
  EXPECT_EQ(b, Internal());
  EXPECT_FALSE(helper()->showing_cloud());
  EXPECT_EQ(u"", Chip());
  // The entries of the cloud tab are gone, also the earlier one.
  EXPECT_LT(controller.GetEntryCount(), entries);
  for (int i = 0; i < controller.GetEntryCount(); ++i) {
    EXPECT_FALSE(
        controller.GetEntryAtIndex(i)->GetURL().SchemeIs("chrome-untrusted"));
  }
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, PausesWhenHiddenAndWhenUnused) {
  CloudTabHelper::timing().hidden_pause = base::Milliseconds(100);
  MoveSite();
  content::WebContents* cloud = contents();
  chrome::AddTabAt(browser(), GURL("about:blank"), -1, /*foreground=*/true);
  CloudTabHelper* hidden = CloudTabHelper::FromWebContents(cloud);
  ASSERT_TRUE(base::test::RunUntil([&] { return hidden->paused(); }));
  // Shown again, it resumes by itself.
  browser()->tab_strip_model()->ActivateTabAt(0);
  EXPECT_TRUE(base::test::RunUntil([&] { return !hidden->paused(); }));

  CloudTabHelper::timing().idle_pause = base::Milliseconds(100);
  ClickPage();
  EXPECT_TRUE(base::test::RunUntil([&] { return hidden->paused(); }));
  EXPECT_EQ("Paused. Click to continue", WaitForCard(contents()));
  CloudTabHelper::timing().idle_pause = base::Minutes(10);
  ClickPage();
  EXPECT_TRUE(base::test::RunUntil([&] { return !hidden->paused(); }));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, ALostConnectionOffersBothWays) {
  CloudTabHelper::timing().reconnect = base::Seconds(2);
  MoveSite();
  {
    base::AutoLock lock(lock_);
    asleep_ = true;
    holder_ = "agent";
    ++revision_;
  }
  // The launcher wakes the sandbox, but an agent holds it now.
  CloudSessions::Get(kHostedMachineId, browser()->GetProfile())->Reset();
  ASSERT_TRUE(base::test::RunUntil([&] { return helper()->lost(); }));
  EXPECT_NE("", WaitForCard(contents()));
  {
    base::AutoLock lock(lock_);
    holder_ = "human";
  }
  ASSERT_TRUE(content::ExecJs(contents(),
                              "document.querySelector('#resume').click()",
                              content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, 1));
  EXPECT_TRUE(base::test::RunUntil([&] { return !helper()->lost(); }));
  // The same cloud page, not a second one.
  EXPECT_EQ(1, Count("pages.create"));
}

// Starting a stopped worker takes a while. The last picture must not look alive
// meanwhile, and a click must not land later.
IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, SaysThatItIsReconnecting) {
  MoveSite();
  {
    base::AutoLock lock(lock_);
    asleep_ = starting_ = true;
    ++revision_;
  }
  EXPECT_EQ("Reconnecting to the cloud…", WaitForCard(contents()));
  ClickAndWaitForAck(contents(), gfx::Point(60, 200));
  const int resizes = Count("page.viewer_resize");
  {
    base::AutoLock lock(lock_);
    starting_ = false;
  }
  AwaitLive();
  for (const std::string& input : Inputs()) {
    EXPECT_FALSE(input.starts_with("mouse down")) << input;
  }
  // The restarted worker is told the size again.
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return Count("page.viewer_resize") > resizes; }));
  ClickPage();
  EXPECT_TRUE(Sent("mouse down left"));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, AClosedTabKeepsItsPageForAWhile) {
  chrome::AddTabAt(browser(), GURL("about:blank"), -1, /*foreground=*/true);
  MoveSite();
  chrome::CloseTab(browser());
  EXPECT_TRUE(Closed().empty());
  // Reopened in time: the same page, without asking.
  chrome::RestoreTab(browser());
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return helper() && helper()->state() ==
                                   CloudTabHelper::State::kCloud; }));
  EXPECT_EQ(Site(), contents()->GetVisibleURL());
  EXPECT_EQ(1, Count("pages.create"));

  CloudTabService::release_delay() = base::Milliseconds(100);
  chrome::CloseTab(browser());
  EXPECT_TRUE(base::test::RunUntil([&] { return Closed().size() == 1; }));
  // Reopened later: it asks before starting the cloud.
  chrome::RestoreTab(browser());
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_EQ("This tab was running in the cloud.", WaitForCard(contents()));
  EXPECT_EQ(Site(), contents()->GetVisibleURL());
  EXPECT_EQ(1, Count("pages.create"));
  helper()->Resume();
  EXPECT_TRUE(base::test::RunUntil([&] { return Count("pages.create") == 2; }));
  EXPECT_TRUE(base::test::RunUntil([&] { return Chip() == u"Cloud"; }));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, ADuplicateGetsItsOwnCloudPage) {
  MoveSite();
  content::WebContents* first = contents();
  chrome::DuplicateTab(browser());
  ASSERT_NE(first, contents());
  EXPECT_TRUE(base::test::RunUntil([&] { return Count("pages.create") == 2; }));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return helper() && !helper()->page_id().empty();
  }));
  CloudTabHelper* original = CloudTabHelper::FromWebContents(first);
  EXPECT_NE(original->cloud_tab_id(), helper()->cloud_tab_id());
  EXPECT_NE(original->page_id(), helper()->page_id());
  EXPECT_EQ(Site(), contents()->GetVisibleURL());
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, AnAddressGivenToTheTabStaysInCloud) {
  MoveSite();
  const GURL b = Site("/title3.html");
  browser()->OpenURL(content::OpenURLParams(b, content::Referrer(),
                                            WindowOpenDisposition::kCurrentTab,
                                            ui::PAGE_TRANSITION_TYPED, false),
                     {});
  ASSERT_TRUE(Shows(b, u"Cloud title3.html"));
  EXPECT_EQ(std::vector<std::string>{"goto"}, Actions());
  EXPECT_TRUE(Internal().SchemeIs("chrome-untrusted"));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, InputGoesToTheCloudPage) {
  MoveSite();
  ClickPage();
  EXPECT_TRUE(Sent("mouse down left"));
  EXPECT_TRUE(Sent("mouse up left"));
  content::SimulateKeyPress(contents(), ui::DomKey::FromCharacter('a'),
                            ui::DomCode::US_A, ui::VKEY_A, false, false, false,
                            false);
  EXPECT_TRUE(Sent("key down a a"));
  EXPECT_TRUE(Sent("key up a"));
  // Ctrl+C copies the cloud page's selection to this computer.
  content::SimulateKeyPress(contents(), ui::DomKey::FromCharacter('c'),
                            ui::DomCode::US_C, ui::VKEY_C,
                            !BUILDFLAG(IS_MAC), false, false,
                            BUILDFLAG(IS_MAC));
  EXPECT_TRUE(base::test::RunUntil([&] {
    return ui::clipboard_test_util::ReadText(
               ui::Clipboard::GetForCurrentThread(),
               ui::ClipboardBuffer::kCopyPaste,
               nullptr) == u"copied in the cloud";
  }));
  // A paste made here reaches the cloud page.
  ASSERT_TRUE(content::ExecJs(contents(), R"(
      const data = new DataTransfer();
      data.setData('text/plain', 'from here');
      document.querySelector('#keys').dispatchEvent(
          new ClipboardEvent('paste', {clipboardData: data}));)",
                              content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, 1));
  EXPECT_TRUE(Sent("text from here"));
}

// A key pressed as soon as this browser has handled a click follows the click.
IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, AKeyNeverOvertakesAClick) {
  MoveSite();
  ClickAndWaitForAck(contents(), gfx::Point(60, 60));
  content::SimulateKeyPress(contents(), ui::DomKey::FromCharacter('a'),
                            ui::DomCode::US_A, ui::VKEY_A, false, false, false,
                            false);
  ASSERT_TRUE(Sent("key up a"));
  const std::vector<std::string> inputs = Inputs();
  EXPECT_LT(std::ranges::find(inputs, "mouse up left"),
            std::ranges::find(inputs, "key down a a"));
}

// What is typed around a copy and a paste stays around them.
IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, CopyAndPasteKeepTheirPlace) {
  MoveSite();
  ClickPage();
  ASSERT_TRUE(Sent("mouse up left"));
  std::vector<cloud_tab::mojom::InputEventPtr> events;
  auto text = cloud_tab::mojom::InputEvent::New();
  text->type = cloud_tab::mojom::InputType::kText;
  text->text = "before";
  events.push_back(text->Clone());
  helper()->SendInput(std::move(events));
  helper()->CopySelection(/*cut=*/true);
  // Longer than one event, and not split inside a character.
  std::string long_text(4095, 'x');
  helper()->Paste(long_text + "\u00e9");
  events.clear();
  text->text = "after";
  events.push_back(text->Clone());
  helper()->SendInput(std::move(events));
  ASSERT_TRUE(Sent("text after"));
  std::vector<std::string> inputs = Inputs();
  EXPECT_EQ((std::vector<std::string>{
                "text before", "copy", "key down Delete", "key up Delete",
                "text " + long_text, "text \u00e9", "text after"}),
            std::vector<std::string>(
                std::ranges::find(inputs, "text before"), inputs.end()));
}

// "Leave this page?" is asked while the tab already shows the other address.
IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, StayingOnAPageThatAsksWorks) {
  MoveSite();
  const GURL b = Site("/title3.html");
  CloudNavigates(b);
  ASSERT_TRUE(Shows(b, u"Cloud title3.html"));
  ClickPage();
  {
    base::AutoLock lock(lock_);
    ask_before_leaving_ = true;
  }
  chrome::GoBack(browser(), ui::mojom::WindowOpenDisposition::kCurrentTab);
  ASSERT_TRUE(base::test::RunUntil([&] {
    return content::EvalJs(contents(),
                           "document.querySelector('#dialog').open",
                           content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, 1)
        .ExtractBool();
  }));
  ASSERT_TRUE(content::ExecJs(
      contents(), "document.querySelector('#dialog-cancel').click()",
      content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, 1));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Count("page.viewer_dialog") == 1; }));
  EXPECT_TRUE(Shows(b, u"Cloud title3.html"));
  base::AutoLock lock(lock_);
  EXPECT_EQ(false, answers_[0].FindBool("accept"));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, ADownloadSaysItIsNotAvailable) {
  MoveSite();
  ASSERT_TRUE(Shows(Site(), u"Cloud title2.html"));
  {
    base::AutoLock lock(lock_);
    downloads_ = 1;
    ++revision_;
  }
  EXPECT_NE(std::string::npos,
            WaitForCard(contents()).find("Downloads are not available"));
}

// A sign-in window that closes itself in the cloud closes here too.
IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, AnOpenedTabThatClosesItselfIsGone) {
  MoveSite();
  ClickPage();
  ASSERT_TRUE(Sent("mouse up left"));
  Open("popup", Site("/title3.html"));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return browser()->tab_strip_model()->count() == 2; }));
  ASSERT_TRUE(base::test::RunUntil([&] {
    return helper()->showing_cloud() && contents()->GetTitle() != u"";
  }));
  {
    base::AutoLock lock(lock_);
    gone_page_ = "page-popup";
  }
  EXPECT_TRUE(base::test::RunUntil(
      [&] { return browser()->tab_strip_model()->count() == 1; }));
}

// The person asked for this tab, so it comes to the front, with its question.
IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, TheMenuBringsTheTabToTheFront) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), Site()));
  chrome::AddTabAt(browser(), GURL("about:blank"), -1, /*foreground=*/true);
  TabStripModel* tabs = browser()->tab_strip_model();
  ASSERT_EQ(1, tabs->active_index());
  tabs->ExecuteContextMenuCommand(0, TabStripModel::CommandMoveToCloudSpace);
  EXPECT_EQ(0, tabs->active_index());
  EXPECT_TRUE(base::test::RunUntil([&] { return Chip() == u"Cloud"; }));
}

// The first move's entries lead to a page that is closed by the second.
IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, ASecondMoveLeavesNoDeadForward) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), Site("/title3.html")));
  MoveSite();
  content::TestNavigationObserver back(contents());
  contents()->GetController().GoBack();
  back.Wait();
  ASSERT_EQ("", Move());
  EXPECT_FALSE(contents()->GetController().CanGoForward());
  EXPECT_EQ(2, Count("pages.create"));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, NoInputFromAHiddenTab) {
  MoveSite();
  content::WebContents* cloud = contents();
  chrome::AddTabAt(browser(), GURL("about:blank"), -1, /*foreground=*/true);
  std::vector<cloud_tab::mojom::InputEventPtr> events;
  auto key = cloud_tab::mojom::InputEvent::New();
  key->type = cloud_tab::mojom::InputType::kKey;
  key->action = cloud_tab::mojom::InputAction::kDown;
  key->key = key->code = "a";
  events.push_back(std::move(key));
  CloudTabHelper::FromWebContents(cloud)->SendInput(std::move(events));
  const int polls = Count("page.viewer_state");
  CloudNavigates(Site("/title3.html"));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Count("page.viewer_state") > polls; }));
  // At most the release that losing the focus sends; never the key.
  for (const std::string& input : Inputs()) {
    EXPECT_EQ("release", input);
  }
}

// As after a click on Back, which leaves the focus in the toolbar.
IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, ScrollsWithoutTheFocus) {
  MoveSite();
  chrome::FocusLocationBar(browser());
  ASSERT_TRUE(base::test::RunUntil([&] {
    return !contents()->GetRenderWidgetHostView()->HasFocus();
  }));
  content::SimulateMouseWheelEvent(contents(), gfx::Point(60, 60),
                                   gfx::Vector2d(0, -120),
                                   blink::WebMouseWheelEvent::kPhaseBegan);
  EXPECT_TRUE(Sent("wheel"));
}

// Waking a sandbox costs money and is for the person's own requests.
IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, ClosingATabDoesNotWakeTheSandbox) {
  chrome::AddTabAt(browser(), Site("/title3.html"), -1, /*foreground=*/true);
  MoveSite();
  CloudTabService::release_delay() = base::Milliseconds(1);
  {
    base::AutoLock lock(lock_);
    asleep_ = true;
  }
  chrome::CloseTab(browser());
  base::test::TestFuture<void> later;
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, later.GetCallback(), base::Seconds(2));
  ASSERT_TRUE(later.Wait());
  {
    base::AutoLock lock(lock_);
    EXPECT_TRUE(asleep_);
  }
  EXPECT_TRUE(Closed().empty());
  // The next thing that needs the cloud also closes the page.
  MoveSite();
  EXPECT_TRUE(base::test::RunUntil([&] {
    return Closed() == std::vector<std::string>{"page-1"};
  }));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, ShowsAndAnswersTheCloudDialog) {
  MoveSite();
  ClickPage();
  {
    base::AutoLock lock(lock_);
    dialog_ = base::DictValue()
                  .Set("dialogId", "d1")
                  .Set("kind", "prompt")
                  .Set("message", "Your name?")
                  .Set("defaultPrompt", "Sam");
    ++revision_;
  }
  EXPECT_EQ("Your name?",
            content::EvalJs(contents(), R"(new Promise(resolve => {
              const check = () => document.querySelector('#dialog').open
                  ? resolve(document.querySelector('#dialog-message')
                                .textContent)
                  : setTimeout(check, 50);
              check();
            }))",
                            content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, 1));
  ASSERT_TRUE(content::ExecJs(contents(),
                              "document.querySelector('#dialog-ok').click()",
                              content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, 1));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return Count("page.viewer_dialog") == 1; }));
  base::AutoLock lock(lock_);
  EXPECT_EQ("Sam", *answers_[0].FindString("text"));
  EXPECT_EQ(true, answers_[0].FindBool("accept"));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, OpensTabsOnlyAfterTheirClick) {
  MoveSite();
  // Nobody clicked: the page is closed.
  Open("popup", Site("/title3.html"));
  ASSERT_TRUE(base::test::RunUntil([&] { return Closed().size() == 1; }));
  EXPECT_EQ(1, browser()->tab_strip_model()->count());

  ClickPage();
  ASSERT_TRUE(Sent("mouse up left"));
  Open("link", Site("/title3.html"));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return browser()->tab_strip_model()->count() == 2; }));
  ASSERT_TRUE(base::test::RunUntil([&] { return helper()->showing_cloud(); }));
  // The fake cloud keeps one history for all pages, so only the page is its
  // own here.
  EXPECT_EQ("page-link", helper()->page_id());
}

// The address bar of a tab the cloud page opened says so from the start.
IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, AnOpenedHttpTabIsNotSecure) {
  MoveSite();
  ClickPage();
  ASSERT_TRUE(Sent("mouse up left"));
  CloudNavigates(GURL("http://cloud.example/plain"));
  Open("link", GURL("http://cloud.example/plain"));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return browser()->tab_strip_model()->count() == 2; }));
  ASSERT_TRUE(base::test::RunUntil([&] { return helper()->showing_cloud(); }));
  LocationBarView* bar =
      BrowserView::GetBrowserViewForBrowser(browser())->GetLocationBarView();
  EXPECT_TRUE(base::test::RunUntil([&] {
    return bar->location_icon_view()->GetText() == u"Not secure";
  }));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, ClaimsNoSecurityAndOffersTheWayBack) {
  MoveSite();
  CloudNavigates(GURL("http://cloud.example/plain"));
  ASSERT_TRUE(Shows(GURL("http://cloud.example/plain"), u"Cloud plain"));
  EXPECT_EQ(security_state::WARNING, GetSecurityLevelFor(contents()));
  CloudNavigates(GURL("https://cloud.example/x"));
  ASSERT_TRUE(Shows(GURL("https://cloud.example/x"), u"Cloud x"));
  EXPECT_EQ(security_state::NONE, GetSecurityLevelFor(contents()));
  EXPECT_FALSE(chrome::CanViewSource(browser()));
  EXPECT_TRUE(browser()->tab_strip_model()->IsContextMenuCommandEnabled(
      0, TabStripModel::CommandMoveToCloudSpace));
  EXPECT_NE(std::u16string::npos,
            tabs::GetAccessibleTabLabel(
                browser()->tab_strip_model()->GetActiveTab(), true)
                .find(u"in the cloud"));
  CloudTabChip::Activate(browser());
  ASSERT_TRUE(chip()->bubble_for_testing());
  chip()->bubble_for_testing()->widget_delegate()->AsDialogDelegate()
      ->AcceptDialog();
  EXPECT_TRUE(
      base::test::RunUntil([&] { return !helper()->showing_cloud(); }));
}

IN_PROC_BROWSER_TEST_F(CloudTabJourneyTest, TurningCloudBrowsingOffEndsTheTab) {
  MoveSite();
  // The switch forces it on in tests, so this is what the setting calls.
  helper()->Disconnect("Cloud browsing is turned off.");
  EXPECT_TRUE(helper()->lost());
  EXPECT_EQ("Cloud browsing is turned off.", WaitForCard(contents()));
}

class CloudTabRestartTest : public CloudTabJourneyTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    CloudTabJourneyTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kRestoreLastSession);
  }
};

IN_PROC_BROWSER_TEST_F(CloudTabRestartTest, PRE_ComesBackAskingFirst) {
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title3.html")));
  base::test::TestFuture<const std::string&> moved;
  CloudTabServiceFactory::GetForProfile(browser()->GetProfile())
      ->MoveTab(contents(), moved.GetCallback());
  ASSERT_EQ("", moved.Get());
  // The address it is at when the browser quits is the one that comes back.
  CloudNavigates(embedded_test_server()->GetURL("/title2.html"));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return contents()->GetTitle() == u"Cloud title2.html"; }));
}

IN_PROC_BROWSER_TEST_F(CloudTabRestartTest, ComesBackAskingFirst) {
  content::WebContents* restored = nullptr;
  TabStripModel* tabs = browser()->tab_strip_model();
  for (int i = 0; i < tabs->count(); ++i) {
    content::WebContents* tab = tabs->GetWebContentsAt(i);
    if (tab->GetVisibleURL().path() == "/title2.html") {
      tabs->ActivateTabAt(i);
      restored = tab;
    }
  }
  ASSERT_TRUE(restored);
  EXPECT_TRUE(content::WaitForLoadStop(restored));
  EXPECT_EQ("This tab was running in the cloud.", WaitForCard(restored));
  // Nothing was asked of the cloud yet.
  {
    base::AutoLock lock(lock_);
    EXPECT_TRUE(methods_.empty());
    // The worker still has the page of the first run.
    history_ = {{1, restored->GetVisibleURL().spec()}};
    index_ = 0;
    pages_ = 1;
  }
  ASSERT_TRUE(content::ExecJs(restored,
                              "document.querySelector('#resume').click()"));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return restored->GetTitle() == u"Cloud title2.html"; }));
  base::AutoLock lock(lock_);
  EXPECT_FALSE(std::ranges::contains(methods_, "pages.create"));
}

// The real worker: run `bun tests/fixtures/local-cloud.ts` and give its origin
// in CLOUD_TAB_TEST_LAUNCHER_ORIGIN.
class CloudTabLocalCloudTest : public InProcessBrowserTest {
 protected:
  // The picture is read back, so drawing must happen.
  void SetUp() override {
    EnablePixelOutput();
    InProcessBrowserTest::SetUp();
  }

  void SetUpCommandLine(base::CommandLine* command_line) override {
    origin_ = base::Environment::Create()
                  ->GetVar("CLOUD_TAB_TEST_LAUNCHER_ORIGIN")
                  .value_or("");
    if (!origin_.empty()) {
      command_line->AppendSwitchASCII(
          "cloudchromium-launcher-origin-for-testing", origin_);
    }
    command_line->AppendSwitch(switches::kEnableCloudBrowsing);
  }

  content::WebContents* contents() {
    return browser()->tab_strip_model()->GetActiveWebContents();
  }

  std::string origin_;
};

IN_PROC_BROWSER_TEST_F(CloudTabLocalCloudTest, ShowsTheCloudPagesPicture) {
  if (origin_.empty()) {
    GTEST_SKIP() << "No local cloud.";
  }
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL a = embedded_test_server()->GetURL("/simple.html");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), a));
  const std::u16string title = contents()->GetTitle();
  base::test::TestFuture<const std::string&> moved;
  CloudTabServiceFactory::GetForProfile(browser()->GetProfile())
      ->MoveTab(contents(), moved.GetCallback());
  ASSERT_EQ("", moved.Get());
  EXPECT_EQ(a, contents()->GetVisibleURL());

  // Waits for a picture of a document newer than `after`.
  auto drawn = [&](int after) {
    return content::EvalJs(contents(),
                           content::JsReplace(R"(new Promise(resolve => {
          const canvas = document.querySelector('#surface');
          const check = () => {
            const drawn = Number(document.body.dataset.drawn ?? -1);
            drawn > $1 && !canvas.hidden && canvas.width > 0
                ? resolve(drawn) : setTimeout(check, 50);
          };
          check();
        }))",
                                              after),
                           content::EXECUTE_SCRIPT_DEFAULT_OPTIONS,
                           /*world_id=*/1)
        .ExtractInt();
  };
  const int first = drawn(-1);
  EXPECT_TRUE(
      base::test::RunUntil([&] { return contents()->GetTitle() == title; }));

  // The picture is the page: black text on white, soon after the first paint.
  const std::string picture =
      content::EvalJs(contents(), R"(new Promise(resolve => {
        const canvas = document.querySelector('#surface');
        const check = () => {
          const data = canvas.getContext('2d')
              .getImageData(0, 0, canvas.width, canvas.height).data;
          let dark = 0;
          for (let i = 0; i < data.length; i += 4) dark += data[i] < 100;
          dark > 20 ? resolve(canvas.toDataURL()) : setTimeout(check, 100);
        };
        check();
      }))",
                      content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, 1)
          .ExtractString();
  EXPECT_TRUE(picture.starts_with("data:image/png"));
  // For looking at it: CLOUD_TAB_TEST_PICTURE names a file for the data URL.
  if (auto path =
          base::Environment::Create()->GetVar("CLOUD_TAB_TEST_PICTURE")) {
    base::ScopedAllowBlockingForTesting allow;
    EXPECT_TRUE(
        base::WriteFile(base::FilePath::FromUTF8Unsafe(*path), picture));
  }

  chrome::Reload(browser(), ui::mojom::WindowOpenDisposition::kCurrentTab);
  ASSERT_TRUE(content::WaitForLoadStop(contents()));
  EXPECT_EQ(a, contents()->GetVisibleURL());
  drawn(first - 1);
}

// Real input through the real worker: type, follow a link, go back, bring the
// tab back.
IN_PROC_BROWSER_TEST_F(CloudTabLocalCloudTest, TypesAndBrowsesOnTheCloudPage) {
  if (origin_.empty()) {
    GTEST_SKIP() << "No local cloud.";
  }
  embedded_test_server()->RegisterRequestHandler(base::BindRepeating(
      [](const net::test_server::HttpRequest& request)
          -> std::unique_ptr<net::test_server::HttpResponse> {
        if (request.relative_url == "/file") {
          auto file = std::make_unique<net::test_server::BasicHttpResponse>();
          file->set_content_type("application/octet-stream");
          file->AddCustomHeader("Content-Disposition",
                                "attachment; filename=a.bin");
          file->set_content("file");
          return file;
        }
        if (request.relative_url != "/form" &&
            request.relative_url != "/next") {
          return nullptr;
        }
        auto response =
            std::make_unique<net::test_server::BasicHttpResponse>();
        response->set_content_type("text/html");
        response->set_content(
            request.relative_url == "/next"
                ? "<title>Next</title><p>Next page</p>"
                : "<title>Form</title>"
                  "<input style='position:absolute;left:0;top:0;width:400px;"
                  "height:100px' onfocus=\"document.title='focused'\" "
                  "oninput=\"document.title='typed '+value\">"
                  "<input type=password style='position:absolute;left:0;"
                  "top:320px;width:400px;height:60px' "
                  "oninput=\"document.title='secret '+value\">"
                  "<a href='/file' style='position:absolute;left:0;top:400px;"
                  "width:400px;height:60px;display:block'>File</a>"
                  "<a href='/next' style='position:absolute;left:0;top:200px;"
                  "width:400px;height:100px;display:block'>Next page</a>");
        return response;
      }));
  ASSERT_TRUE(embedded_test_server()->Start());
  const GURL form = embedded_test_server()->GetURL("/form");
  const GURL next = embedded_test_server()->GetURL("/next");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), form));
  base::test::TestFuture<const std::string&> moved;
  CloudTabServiceFactory::GetForProfile(browser()->GetProfile())
      ->MoveTab(contents(), moved.GetCallback());
  ASSERT_EQ("", moved.Get());
  auto drawn = [&] {
    return content::EvalJs(contents(), R"(new Promise(resolve => {
          const canvas = document.querySelector('#surface');
          const check = () => canvas && !canvas.hidden && canvas.width > 0
              ? resolve(true) : setTimeout(check, 50);
          check();
        }))",
                           content::EXECUTE_SCRIPT_DEFAULT_OPTIONS, 1)
        .ExtractBool();
  };
  auto title_is = [&](const std::u16string& title) {
    return base::test::RunUntil(
        [&] { return contents()->GetTitle() == title; });
  };
  auto click = [&](int y) {
    ClickAndWaitForAck(contents(), gfx::Point(100, y));
  };
  ASSERT_TRUE(drawn());
  content::WaitForCopyableViewInWebContents(contents());
  // Typed straight after the click, before its answer is back.
  click(50);
  content::SimulateKeyPress(contents(), ui::DomKey::FromCharacter('h'),
                            ui::DomCode::US_H, ui::VKEY_H, false, false, false,
                            false);
  content::SimulateKeyPress(contents(), ui::DomKey::FromCharacter('i'),
                            ui::DomCode::US_I, ui::VKEY_I, false, false, false,
                            false);
  ASSERT_TRUE(title_is(u"typed hi"));
  EXPECT_EQ(form, contents()->GetVisibleURL());

  // A password from this computer's clipboard, and a download.
  click(350);
  CloudTabHelper::FromWebContents(contents())->Paste("from here");
  ASSERT_TRUE(title_is(u"secret from here"));
  click(430);
  EXPECT_NE(std::string::npos,
            WaitForCard(contents()).find("Downloads are not available"));

  click(250);
  ASSERT_TRUE(title_is(u"Next"));
  EXPECT_EQ(next, contents()->GetVisibleURL());
  contents()->GetController().GoBack();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return contents()->GetVisibleURL() == form; }));

  content::TestNavigationObserver loaded(contents());
  CloudTabHelper::FromWebContents(contents())->BringBack();
  loaded.Wait();
  EXPECT_EQ(form,
            contents()->GetController().GetLastCommittedEntry()->GetURL());
  ASSERT_TRUE(title_is(u"Form"));
}

}  // namespace
}  // namespace cloud_chrome::cloud_tabs
