// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/native_page_runtime.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/devtools_agent_host.h"
#include "ui/accessibility/ax_enum_util.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"

namespace cloud_chrome::automation {
namespace {

constexpr char kProtocolVersion[] = "v1";
constexpr size_t kMaxRequestIdBytes = 128;
constexpr size_t kMaxPageIdBytes = 256;
constexpr size_t kMaxSnapshotNodes = 2048;
constexpr base::TimeDelta kMaxCommandDuration = base::Seconds(120);
constexpr base::TimeDelta kMaxSnapshotDuration = base::Seconds(20);
constexpr base::TimeDelta kTransferCloseWait = base::Seconds(10);
constexpr base::TimeDelta kLateTransferCloseProofWindow = base::Minutes(2);

NativePageRuntime::Error ErrorFor(std::string code, std::string message) {
  return {.code = std::move(code), .message = std::move(message)};
}

std::optional<uint64_t> ReadSafeUnsigned(const base::Value* value) {
  if (!value) {
    return std::nullopt;
  }
  if (const std::optional<int> integer = value->GetIfInt()) {
    if (*integer < 0) {
      return std::nullopt;
    }
    return static_cast<uint64_t>(*integer);
  }
  const std::optional<double> number = value->GetIfDouble();
  if (!number || !std::isfinite(*number) || *number < 0 ||
      std::trunc(*number) != *number || *number > 9007199254740991.0) {
    return std::nullopt;
  }
  return static_cast<uint64_t>(*number);
}

int CurrentNavigationEntryId(content::WebContents* web_contents) {
  if (!web_contents) {
    return 0;
  }
  content::NavigationEntry* entry =
      web_contents->GetController().GetLastCommittedEntry();
  return entry ? entry->GetUniqueID() : 0;
}

std::string CurrentUrl(content::WebContents* web_contents) {
  return web_contents ? web_contents->GetLastCommittedURL().spec()
                      : std::string();
}

}  // namespace

class NativePageRuntime::PageObserver final
    : public content::WebContentsObserver {
 public:
  PageObserver(base::WeakPtr<NativePageRuntime> runtime,
               std::string page_id,
               content::WebContents* web_contents)
      : content::WebContentsObserver(web_contents),
        runtime_(std::move(runtime)),
        page_id_(std::move(page_id)) {}

  PageObserver(const PageObserver&) = delete;
  PageObserver& operator=(const PageObserver&) = delete;
  ~PageObserver() override = default;

  bool BeginNavigation(base::Time deadline,
                       base::OnceCallback<void(bool)> callback) {
    if (navigation_callback_) {
      return false;
    }
    navigation_callback_ = std::move(callback);
    navigation_timer_.Start(
        FROM_HERE,
        std::max(base::Milliseconds(1), deadline - base::Time::Now()),
        base::BindOnce(&PageObserver::OnNavigationTimeout,
                       weak_factory_.GetWeakPtr()));
    return true;
  }

  void SetNavigationId(int64_t navigation_id) {
    if (!navigation_callback_) {
      return;
    }
    navigation_id_ = navigation_id;
    if (completed_navigation_ &&
        completed_navigation_->first == navigation_id) {
      FinishNavigation(completed_navigation_->second);
    }
  }

  void CancelNavigation() { FinishNavigation(/*committed=*/false); }

  bool BeginTransferClose(
      std::string expected_document_identity,
      std::string expected_url,
      base::OnceCallback<void(std::optional<Error>)> callback,
      base::RepeatingClosure on_confirmed_closed) {
    if (navigation_callback_ || close_callback_ || close_confirmed_callback_) {
      return false;
    }
    close_expected_document_identity_ =
        std::move(expected_document_identity);
    close_expected_url_ = std::move(expected_url);
    close_callback_ = std::move(callback);
    close_confirmed_callback_ = std::move(on_confirmed_closed);
    close_timer_.Start(FROM_HERE, kTransferCloseWait,
                       base::BindOnce(&PageObserver::OnCloseTimeout,
                                      weak_factory_.GetWeakPtr()));
    close_proof_timer_.Start(
        FROM_HERE, kLateTransferCloseProofWindow,
        base::BindOnce(&PageObserver::ExpireCloseProof,
                       weak_factory_.GetWeakPtr()));
    return true;
  }

  bool CanBeginTransferClose() const {
    return !navigation_callback_ && !close_callback_ &&
           !close_confirmed_callback_;
  }

  void CancelTransferClose() {
    close_confirmed_callback_.Reset();
    close_expected_document_identity_.clear();
    close_expected_url_.clear();
    close_proof_timer_.Stop();
    FinishTransferClose(
        ErrorFor("REF_STALE", "native transfer source changed before close"));
  }

  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (!handle || !handle->IsInPrimaryMainFrame()) {
      return;
    }
    if (handle->HasCommitted() && !handle->IsSameDocument() && runtime_) {
      runtime_->OnDocumentNavigation(page_id_, web_contents());
    }
    if (close_confirmed_callback_ &&
        (CurrentUrl(web_contents()) != close_expected_url_ ||
         content::DevToolsAgentHost::GetPrimaryDocumentIdentityFor(
             web_contents()) != close_expected_document_identity_)) {
      // A late close callback belongs only to the exact document and URL that
      // the transfer reserved. Navigation after a canceled beforeunload must
      // never become evidence that the old page was closed.
      CancelTransferClose();
    }
    if (!navigation_callback_) {
      return;
    }
    const int64_t navigation_id = handle->GetNavigationId();
    const bool committed = handle->HasCommitted();
    if (navigation_id_ && *navigation_id_ == navigation_id) {
      FinishNavigation(committed);
      return;
    }
    if (!navigation_id_) {
      completed_navigation_ = std::make_pair(navigation_id, committed);
    }
  }

  void BeforeUnloadDialogCancelled() override {
    if (close_callback_ || close_confirmed_callback_) {
      CancelTransferClose();
    }
  }

  void WebContentsDestroyed() override {
    FinishNavigation(/*committed=*/false);
    if (close_confirmed_callback_) {
      close_confirmed_callback_.Run();
      close_confirmed_callback_.Reset();
    }
    close_proof_timer_.Stop();
    FinishTransferClose(std::nullopt);
    if (runtime_) {
      runtime_->OnPageDestroyed(page_id_);
    }
  }

 private:
  void OnNavigationTimeout() { FinishNavigation(/*committed=*/false); }

  void OnCloseTimeout() {
    // ClosePage only requests closure; a renderer may still be running an
    // unload handler. Keep the separately bounded observer callback so a
    // later actual WebContents destruction can reconcile the transfer.
    FinishTransferClose(ErrorFor(
        "OUTCOME_UNKNOWN", "native tab closure was not confirmed in time"));
  }

  void ExpireCloseProof() { close_confirmed_callback_.Reset(); }

  void FinishTransferClose(std::optional<Error> error) {
    close_timer_.Stop();
    if (close_callback_) {
      std::move(close_callback_).Run(std::move(error));
    }
  }

  void FinishNavigation(bool committed) {
    navigation_timer_.Stop();
    navigation_id_.reset();
    completed_navigation_.reset();
    if (navigation_callback_) {
      std::move(navigation_callback_).Run(committed);
    }
  }

  base::WeakPtr<NativePageRuntime> runtime_;
  const std::string page_id_;
  base::OneShotTimer navigation_timer_;
  base::OneShotTimer close_timer_;
  base::OneShotTimer close_proof_timer_;
  base::OnceCallback<void(bool)> navigation_callback_;
  base::OnceCallback<void(std::optional<Error>)> close_callback_;
  base::RepeatingClosure close_confirmed_callback_;
  std::string close_expected_document_identity_;
  std::string close_expected_url_;
  std::optional<int64_t> navigation_id_;
  std::optional<std::pair<int64_t, bool>> completed_navigation_;
  base::WeakPtrFactory<PageObserver> weak_factory_{this};
};

NativePageRuntime::NativePageRuntime(
    base::WeakPtr<spaces::SpaceBrowserService> service,
    std::string local_space_id,
    std::string product_space_id,
    std::string channel_token,
    std::string profile_ref,
    uint64_t runtime_generation,
    Options options)
    : service_(std::move(service)),
      local_space_id_(std::move(local_space_id)),
      product_space_id_(std::move(product_space_id)),
      channel_token_(std::move(channel_token)),
      profile_ref_(std::move(profile_ref)),
      runtime_generation_(runtime_generation),
      options_(options) {}

NativePageRuntime::~NativePageRuntime() {
  weak_factory_.InvalidateWeakPtrs();
}

base::expected<NativePageRuntime::ParsedCommand, NativePageRuntime::Error>
NativePageRuntime::ParseCommand(base::DictValue command, base::Time now) {
  const std::string* protocol = command.FindString("protocolVersion");
  const std::string* request_id = command.FindString("requestId");
  const std::string* space_id = command.FindString("spaceId");
  const std::string* method = command.FindString("method");
  const std::string* page_id = command.FindString("pageId");
  if (!protocol || *protocol != kProtocolVersion || !request_id ||
      request_id->empty() || request_id->size() > kMaxRequestIdBytes ||
      !space_id || space_id->empty() || !method || method->empty()) {
    return base::unexpected(ErrorFor(
        "INVALID_ARGUMENT", "native page command envelope is invalid"));
  }
  if (*method != "pages.list" && *method != "page.snapshot" &&
      *method != "page.goto" && *method != "page.wait_for") {
    return base::unexpected(
        ErrorFor("INVALID_ARGUMENT",
                 "native profile does not support this page method"));
  }
  if (*method != "pages.list" &&
      (!page_id || page_id->empty() || page_id->size() > kMaxPageIdBytes)) {
    return base::unexpected(ErrorFor(
        "INVALID_ARGUMENT", "page commands require a valid native pageId"));
  }
  const std::optional<uint64_t> epoch =
      ReadSafeUnsigned(command.Find("expectedEpoch"));
  const std::optional<uint64_t> generation =
      ReadSafeUnsigned(command.Find("expectedRuntimeGeneration"));
  const std::optional<uint64_t> deadline_ms =
      ReadSafeUnsigned(command.Find("deadlineMs"));
  const base::DictValue* params = command.FindDict("params");
  if (!epoch || *epoch == 0 || !generation || *generation == 0 ||
      !deadline_ms || !params ||
      *deadline_ms >
          static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
    return base::unexpected(ErrorFor(
        "INVALID_ARGUMENT", "native page command is missing a valid fence"));
  }
  const base::Time deadline = base::Time::FromMillisecondsSinceUnixEpoch(
      static_cast<int64_t>(*deadline_ms));
  if (deadline <= now) {
    return base::unexpected(
        ErrorFor("DEADLINE_EXCEEDED", "native page command deadline expired"));
  }
  if (deadline - now > kMaxCommandDuration) {
    return base::unexpected(ErrorFor(
        "INVALID_ARGUMENT", "native page command deadline exceeds the limit"));
  }

  std::optional<uint64_t> document_generation;
  if (const base::Value* value = command.Find("expectedDocumentGeneration")) {
    document_generation = ReadSafeUnsigned(value);
    if (!document_generation) {
      return base::unexpected(ErrorFor(
          "INVALID_ARGUMENT", "expectedDocumentGeneration must be an integer"));
    }
  }

  ParsedCommand parsed;
  parsed.request_id = *request_id;
  parsed.space_id = *space_id;
  parsed.method = *method;
  parsed.page_id = page_id ? *page_id : std::string();
  parsed.expected_epoch = *epoch;
  parsed.expected_runtime_generation = *generation;
  parsed.expected_document_generation = document_generation;
  parsed.deadline = deadline;
  parsed.params = params->Clone();
  return base::ok(std::move(parsed));
}

std::optional<NativePageRuntime::Error> NativePageRuntime::ValidateAuthority(
    Profile* profile,
    std::string_view principal_id,
    const ParsedCommand& command) const {
  if (!service_ || !profile || principal_id.empty()) {
    return ErrorFor("NOT_AUTHORIZED",
                    "native profile authority is unavailable");
  }
  const auto binding = service_->GetNativeSpaceBinding(local_space_id_);
  // SP-05: the bound Space must still belong to the command's profile. The
  // profile cannot be resolved to a single Space any more (one profile owns
  // many Spaces), so the binding's own registration carries the check.
  if (!binding || binding->product_space_id != product_space_id_ ||
      binding->local_space_id != local_space_id_ ||
      binding->channel_token != channel_token_ ||
      binding->profile_ref != profile_ref_ ||
      binding->native_instance_id != service_->native_instance_id() ||
      binding->runtime_generation != runtime_generation_ ||
      profile->GetPath().AsUTF8Unsafe() != profile_ref_ ||
      !service_->registry() ||
      service_->registry()->GetProfile(local_space_id_) != profile) {
    return ErrorFor("RUNTIME_REPLACED",
                    "native Space/profile binding is no longer current");
  }
  if (command.expected_runtime_generation != runtime_generation_ ||
      command.request_id.empty()) {
    return ErrorFor("RUNTIME_REPLACED",
                    "native page command has a stale runtime generation");
  }
  const auto* leases = service_->control_leases();
  if (!leases) {
    return ErrorFor("NOT_AUTHORIZED", "native control lease is unavailable");
  }
  switch (leases->CheckCommand(local_space_id_, command.expected_epoch,
                               command.expected_runtime_generation,
                               base::Time::Now())) {
    case spaces::SpaceControlLeaseRegistry::FenceResult::kNotAuthorized:
      return ErrorFor("NOT_AUTHORIZED", "native Space has no active lease");
    case spaces::SpaceControlLeaseRegistry::FenceResult::kLeaseStale:
      return ErrorFor("LEASE_STALE", "native Space lease epoch is stale");
    case spaces::SpaceControlLeaseRegistry::FenceResult::kRuntimeReplaced:
      return ErrorFor("RUNTIME_REPLACED",
                      "native Space runtime generation is stale");
    case spaces::SpaceControlLeaseRegistry::FenceResult::kAllowed:
      break;
  }
  const auto lease = leases->GetLease(local_space_id_);
  if (!lease ||
      lease->holder != spaces::SpaceControlLeaseRegistry::Holder::kAgent ||
      lease->principal_id != principal_id) {
    return ErrorFor(
        "NOT_AUTHORIZED",
        "native page command principal does not hold the agent lease");
  }
  if (command.deadline <= base::Time::Now()) {
    return ErrorFor("DEADLINE_EXCEEDED",
                    "native page command deadline expired");
  }
  return std::nullopt;
}

std::string NativePageRuntime::PageId(
    content::WebContents* web_contents) const {
  return PageIdFor(local_space_id_, web_contents);
}

// static
std::string NativePageRuntime::PageIdFor(std::string_view local_space_id,
                                         content::WebContents* web_contents) {
  if (!web_contents) {
    return {};
  }
  return base::StrCat({"native-", local_space_id, "-",
                       web_contents->GetUniqueToken().ToString()});
}

NativePageRuntime::ResolvedPage NativePageRuntime::FindPage(
    std::string_view page_id) {
  ResolvedPage resolved;
  if (!service_ || !service_->registry() ||
      !GlobalBrowserCollection::GetInstance()) {
    return resolved;
  }
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* browser) {
        if (!browser || !browser->GetTabStripModel()) {
          return true;
        }
        const auto bound_space =
            service_->registry()->GetSpaceForBrowserWindow(browser);
        if (!bound_space || *bound_space != local_space_id_) {
          return true;
        }
        TabStripModel* tabs = browser->GetTabStripModel();
        for (int index = 0; index < tabs->count(); ++index) {
          content::WebContents* web_contents = tabs->GetWebContentsAt(index);
          if (!web_contents || PageId(web_contents) != page_id) {
            continue;
          }
          resolved.web_contents = web_contents;
          resolved.page_id = std::string(page_id);
          resolved.state = &SyncPageState(page_id, web_contents);
          resolved.active = browser->IsActive() &&
                            tabs->GetActiveWebContents() == web_contents;
          EnsurePageObserver(std::string(page_id), web_contents);
          return false;
        }
        return true;
      });
  return resolved;
}

NativePageRuntime::PageState& NativePageRuntime::SyncPageState(
    std::string_view page_id,
    content::WebContents* web_contents) {
  PageState& state = page_states_[std::string(page_id)];
  const int entry_id = CurrentNavigationEntryId(web_contents);
  const std::string url = CurrentUrl(web_contents);
  if (!state.initialized) {
    state.document_generation =
        entry_id > 0 ? static_cast<uint64_t>(entry_id) : 1;
    state.last_navigation_entry_id = entry_id;
    state.last_url = url;
    state.initialized = true;
  } else if (state.last_navigation_entry_id != entry_id ||
             state.last_url != url) {
    state.document_generation = entry_id > 0 ? static_cast<uint64_t>(entry_id)
                                             : state.document_generation + 1;
    state.last_navigation_entry_id = entry_id;
    state.last_url = url;
  }
  return state;
}

void NativePageRuntime::EnsurePageObserver(std::string page_id,
                                           content::WebContents* web_contents) {
  if (!page_observers_.contains(page_id)) {
    page_observers_.emplace(
        page_id, std::make_unique<PageObserver>(weak_factory_.GetWeakPtr(),
                                                page_id, web_contents));
  }
}

void NativePageRuntime::OnDocumentNavigation(
    std::string_view page_id,
    content::WebContents* web_contents) {
  if (!web_contents) {
    return;
  }
  PageState& state = page_states_[std::string(page_id)];
  const int entry_id = CurrentNavigationEntryId(web_contents);
  if (!state.initialized) {
    state.document_generation =
        entry_id > 0 ? static_cast<uint64_t>(entry_id) : 1;
    state.initialized = true;
  } else {
    state.document_generation = entry_id > 0 ? static_cast<uint64_t>(entry_id)
                                             : state.document_generation + 1;
  }
  state.last_navigation_entry_id = entry_id;
  state.last_url = CurrentUrl(web_contents);
}

void NativePageRuntime::OnPageDestroyed(std::string page_id) {
  page_states_.erase(page_id);
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&NativePageRuntime::RemovePageObserver,
                     weak_factory_.GetWeakPtr(), std::move(page_id)));
}

void NativePageRuntime::RemovePageObserver(std::string page_id) {
  page_observers_.erase(page_id);
}

base::DictValue NativePageRuntime::PageSummary(
    std::string_view page_id,
    content::WebContents* web_contents,
    bool active,
    uint64_t runtime_generation) {
  PageState& state = SyncPageState(page_id, web_contents);
  base::DictValue summary;
  summary.Set("pageId", std::string(page_id));
  summary.Set("spaceId", product_space_id_);
  summary.Set("runtimeGeneration", static_cast<int>(runtime_generation));
  summary.Set("documentGeneration",
              static_cast<int>(state.document_generation));
  summary.Set("transferGeneration",
              static_cast<int>(state.document_generation));
  summary.Set("url", CurrentUrl(web_contents));
  summary.Set("title", base::UTF16ToUTF8(web_contents->GetTitle()));
  summary.Set("active", active);
  summary.Set("lifecycleState", "open");
  return summary;
}

void NativePageRuntime::Execute(Profile* profile,
                                std::string principal_id,
                                base::DictValue command,
                                Callback callback) {
  auto parsed = ParseCommand(std::move(command), base::Time::Now());
  if (!parsed.has_value()) {
    std::move(callback).Run(base::unexpected(std::move(parsed.error())));
    return;
  }
  if (parsed->space_id != product_space_id_) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("NOT_AUTHORIZED",
                 "native page command targets another product Space")));
    return;
  }
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, *parsed)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  switch (parsed->method == "pages.list"      ? 0
          : parsed->method == "page.snapshot" ? 1
          : parsed->method == "page.goto"     ? 2
                                              : 3) {
    case 0:
      ExecuteList(profile, *parsed, std::move(principal_id),
                  std::move(callback));
      return;
    case 1:
      ExecuteSnapshot(profile, std::move(*parsed), std::move(principal_id),
                      std::move(callback));
      return;
    case 2:
      ExecuteGoto(profile, std::move(*parsed), std::move(principal_id),
                  std::move(callback));
      return;
    case 3:
      ExecuteWait(profile, std::move(*parsed), std::move(principal_id),
                  std::move(callback));
      return;
  }
}

std::optional<NativePageRuntime::Error>
NativePageRuntime::ValidateHumanTransferAuthority(
    Profile* profile,
    std::string_view principal_id,
    uint64_t expected_epoch) const {
  if (!service_ || !profile || principal_id.empty()) {
    return ErrorFor("NOT_AUTHORIZED", "native transfer authority is unavailable");
  }
  const auto binding = service_->GetNativeSpaceBinding(local_space_id_);
  // SP-05: the bound Space must still belong to this profile; per profile the
  // identity is the binding's own registration, not the profile's first Space.
  if (!binding || binding->local_space_id != local_space_id_ ||
      binding->product_space_id != product_space_id_ ||
      binding->channel_token != channel_token_ ||
      binding->profile_ref != profile_ref_ ||
      binding->native_instance_id != service_->native_instance_id() ||
      binding->runtime_generation != runtime_generation_ ||
      profile->GetPath().AsUTF8Unsafe() != profile_ref_ ||
      !service_->registry() ||
      service_->registry()->GetProfile(local_space_id_) != profile) {
    return ErrorFor("RUNTIME_REPLACED", "native transfer binding changed");
  }
  const auto* leases = service_->control_leases();
  if (!leases || leases->CheckCommand(local_space_id_, expected_epoch,
                                      runtime_generation_, base::Time::Now()) !=
                     spaces::SpaceControlLeaseRegistry::FenceResult::kAllowed) {
    return ErrorFor("LEASE_STALE", "native transfer lease is stale");
  }
  const auto lease = leases->GetLease(local_space_id_);
  if (!lease || lease->holder !=
                    spaces::SpaceControlLeaseRegistry::Holder::kHuman ||
      lease->principal_id != principal_id) {
    return ErrorFor("NOT_AUTHORIZED",
                    "native transfer requires the current human lease");
  }
  return std::nullopt;
}

base::expected<std::vector<NativePageRuntime::TransferSource>,
               NativePageRuntime::Error>
NativePageRuntime::ListTransferSources(Profile* profile,
                                       std::string_view principal_id,
                                       uint64_t expected_epoch) {
  if (std::optional<Error> error = ValidateHumanTransferAuthority(
          profile, principal_id, expected_epoch)) {
    return base::unexpected(std::move(*error));
  }
  if (!service_ || !service_->registry() ||
      !GlobalBrowserCollection::GetInstance()) {
    return base::unexpected(ErrorFor(
        "RUNTIME_REPLACED", "native browser window registry is unavailable"));
  }
  std::vector<TransferSource> sources;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* browser) {
        if (!browser || !browser->GetTabStripModel()) {
          return true;
        }
        const auto bound_space =
            service_->registry()->GetSpaceForBrowserWindow(browser);
        if (!bound_space || *bound_space != local_space_id_) {
          return true;
        }
        TabStripModel* tabs = browser->GetTabStripModel();
        for (int index = 0; index < tabs->count(); ++index) {
          content::WebContents* contents = tabs->GetWebContentsAt(index);
          const GURL url = contents ? contents->GetLastCommittedURL() : GURL();
          if (!contents || contents->GetBrowserContext() != profile ||
              contents->GetController().GetPendingEntry() ||
              (!url.SchemeIsHTTPOrHTTPS()) || url.has_username() ||
              url.has_password()) {
            continue;
          }
          const std::string page_id = PageId(contents);
          PageState& state = SyncPageState(page_id, contents);
          EnsurePageObserver(page_id, contents);
          const std::optional<std::string> document_identity =
              content::DevToolsAgentHost::GetPrimaryDocumentIdentityFor(
                  contents);
          if (!document_identity || document_identity->empty()) {
            continue;
          }
          sources.push_back(TransferSource{
              .page_id = page_id,
              .title = base::UTF16ToUTF8(contents->GetTitle()),
              .url = url.spec(),
              .tab_generation = state.document_generation,
              .document_identity = *document_identity,
          });
        }
        return true;
      });
  return sources;
}

base::expected<base::DictValue, NativePageRuntime::Error>
NativePageRuntime::SnapshotTransferSource(
    Profile* profile,
    std::string_view principal_id,
    uint64_t expected_epoch,
    std::string_view page_id,
    uint64_t expected_tab_generation,
    std::string_view expected_document_identity,
    std::string_view expected_url) {
  if (std::optional<Error> error = ValidateHumanTransferAuthority(
          profile, principal_id, expected_epoch)) {
    return base::unexpected(std::move(*error));
  }
  ResolvedPage page = FindPage(page_id);
  if (!page.web_contents || !page.state ||
      page.web_contents->GetBrowserContext() != profile ||
      page.web_contents->GetController().GetPendingEntry() ||
      page.state->document_generation != expected_tab_generation ||
      CurrentUrl(page.web_contents) != expected_url) {
    return base::unexpected(
        ErrorFor("REF_STALE", "native transfer source changed"));
  }
  const std::optional<std::string> current_identity =
      content::DevToolsAgentHost::GetPrimaryDocumentIdentityFor(
          page.web_contents);
  if (!current_identity || *current_identity != expected_document_identity) {
    return base::unexpected(
        ErrorFor("REF_STALE", "native transfer document changed"));
  }
  base::DictValue snapshot;
  snapshot.Set("lifecycleState", "open");
  snapshot.Set("pageId", std::string(page_id));
  snapshot.Set("tabGeneration",
               static_cast<double>(page.state->document_generation));
  snapshot.Set("documentIdentity", *current_identity);
  snapshot.Set("url", CurrentUrl(page.web_contents));
  return base::DictValue().Set("result", std::move(snapshot));
}

void NativePageRuntime::CloseTransferSourceIfUnchanged(
    Profile* profile,
    std::string_view principal_id,
    uint64_t expected_epoch,
    std::string_view page_id,
    uint64_t expected_tab_generation,
    std::string_view expected_document_identity,
    std::string_view expected_url,
    base::Time command_deadline,
    Callback callback,
    base::RepeatingClosure on_confirmed_closed) {
  if (command_deadline <= base::Time::Now()) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("DEADLINE_EXCEEDED", "native transfer deadline expired")));
    return;
  }
  if (std::optional<Error> error = ValidateHumanTransferAuthority(
          profile, principal_id, expected_epoch)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  ResolvedPage page = FindPage(page_id);
  if (!page.web_contents || !page.state ||
      page.web_contents->GetBrowserContext() != profile ||
      page.web_contents->GetController().GetPendingEntry() ||
      page.state->document_generation != expected_tab_generation ||
      CurrentUrl(page.web_contents) != expected_url) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("REF_STALE", "native transfer source changed before close")));
    return;
  }
  const std::optional<std::string> current_identity =
      content::DevToolsAgentHost::GetPrimaryDocumentIdentityFor(
          page.web_contents);
  if (!current_identity || *current_identity != expected_document_identity) {
    std::move(callback).Run(base::unexpected(ErrorFor(
        "REF_STALE", "native transfer document changed before close")));
    return;
  }
  if (std::optional<Error> error = ValidateHumanTransferAuthority(
          profile, principal_id, expected_epoch)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  const auto observer = page_observers_.find(std::string(page_id));
  if (observer == page_observers_.end() ||
      !observer->second->CanBeginTransferClose()) {
    std::move(callback).Run(base::unexpected(ErrorFor(
        "OUTCOME_UNKNOWN", "native tab closure could not be observed")));
    return;
  }
  const bool observer_started = observer->second->BeginTransferClose(
      std::string(expected_document_identity), std::string(expected_url),
      base::BindOnce(&NativePageRuntime::OnTransferSourceCloseFinished,
                     weak_factory_.GetWeakPtr(), profile,
                     std::string(principal_id), expected_epoch,
                     std::move(callback)),
      base::BindRepeating(
          [](base::WeakPtr<NativePageRuntime> runtime, Profile* profile,
             std::string principal_id, uint64_t expected_epoch,
             base::RepeatingClosure on_confirmed_closed) {
            if (!runtime ||
                runtime->ValidateHumanTransferAuthority(
                    profile, principal_id, expected_epoch)) {
              return;
            }
            on_confirmed_closed.Run();
          },
          weak_factory_.GetWeakPtr(), profile, std::string(principal_id),
          expected_epoch, std::move(on_confirmed_closed)));
  DCHECK(observer_started);
  if (command_deadline <= base::Time::Now() ||
      ValidateHumanTransferAuthority(profile, principal_id, expected_epoch)) {
    observer->second->CancelTransferClose();
    return;
  }

  // Use Chromium's tab-strip close path, which runs the same beforeunload
  // lifecycle as a user closing a tab. ClosePage() bypasses this UI path for
  // background tabs and could destroy an unsaved source without confirmation.
  BrowserWindowInterface* source_browser = nullptr;
  int source_index = TabStripModel::kNoTab;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* browser) {
        if (!browser || !browser->GetTabStripModel()) {
          return true;
        }
        const auto bound_space =
            service_->registry()->GetSpaceForBrowserWindow(browser);
        if (!bound_space || *bound_space != local_space_id_) {
          return true;
        }
        TabStripModel* tabs = browser->GetTabStripModel();
        const int index = tabs->GetIndexOfWebContents(page.web_contents);
        if (index == TabStripModel::kNoTab) {
          return true;
        }
        source_browser = browser;
        source_index = index;
        return false;
      });
  const std::optional<std::string> close_identity =
      page.web_contents
          ? content::DevToolsAgentHost::GetPrimaryDocumentIdentityFor(
                page.web_contents)
          : std::nullopt;
  if (!source_browser || source_index == TabStripModel::kNoTab ||
      page.web_contents->GetBrowserContext() != profile ||
      page.web_contents->GetController().GetPendingEntry() ||
      page.state->document_generation != expected_tab_generation ||
      CurrentUrl(page.web_contents) != expected_url ||
      !close_identity || *close_identity != expected_document_identity ||
      command_deadline <= base::Time::Now() ||
      ValidateHumanTransferAuthority(profile, principal_id, expected_epoch)) {
    observer->second->CancelTransferClose();
    return;
  }
  TabStripModel::SetBeforeUnloadCloseGuard(
      page.web_contents,
      base::BindRepeating(
          [](base::WeakPtr<NativePageRuntime> runtime, Profile* profile,
             std::string principal_id, uint64_t expected_epoch,
             std::string page_id, uint64_t expected_tab_generation,
             std::string expected_document_identity,
             std::string expected_url, base::Time command_deadline) {
            if (!runtime) {
              return false;
            }
            ResolvedPage current = runtime->FindPage(page_id);
            const std::optional<std::string> current_identity =
                current.web_contents
                    ? content::DevToolsAgentHost::
                          GetPrimaryDocumentIdentityFor(current.web_contents)
                    : std::nullopt;
            const bool authorized =
                !runtime->ValidateHumanTransferAuthority(
                    profile, principal_id, expected_epoch) &&
                current.web_contents && current.state &&
                current.web_contents->GetBrowserContext() == profile &&
                !current.web_contents->GetController().GetPendingEntry() &&
                current.state->document_generation ==
                    expected_tab_generation &&
                CurrentUrl(current.web_contents) == expected_url &&
                current_identity &&
                *current_identity == expected_document_identity &&
                command_deadline > base::Time::Now();
            if (!authorized) {
              auto close_observer = runtime->page_observers_.find(page_id);
              if (close_observer != runtime->page_observers_.end()) {
                close_observer->second->CancelTransferClose();
              }
            }
            return authorized;
          },
          weak_factory_.GetWeakPtr(), profile, std::string(principal_id),
          expected_epoch, std::string(page_id), expected_tab_generation,
          std::string(expected_document_identity), std::string(expected_url),
          command_deadline));
  // Closing can synchronously destroy the WebContents and erase its PageState
  // through PageObserver::WebContentsDestroyed(). Do not retain non-owning
  // pointers to either object across that re-entrant destruction boundary.
  page.web_contents = nullptr;
  page.state = nullptr;
  source_browser->GetTabStripModel()->CloseWebContentsAt(
      source_index, TabCloseTypes::CLOSE_USER_GESTURE);
}

void NativePageRuntime::OnTransferSourceCloseFinished(
    Profile* profile,
    std::string principal_id,
    uint64_t expected_epoch,
    Callback callback,
    std::optional<Error> close_error) {
  if (close_error) {
    std::move(callback).Run(base::unexpected(std::move(*close_error)));
    return;
  }
  if (std::optional<Error> error = ValidateHumanTransferAuthority(
          profile, principal_id, expected_epoch)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  base::DictValue closed;
  closed.Set("closed", true);
  std::move(callback).Run(base::ok(
      base::DictValue().Set("result", std::move(closed))));
}

void NativePageRuntime::ExecuteList(Profile* profile,
                                    const ParsedCommand& command,
                                    std::string principal_id,
                                    Callback callback) {
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, command)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  if (!service_ || !service_->registry() ||
      !GlobalBrowserCollection::GetInstance()) {
    std::move(callback).Run(base::unexpected(ErrorFor(
        "RUNTIME_REPLACED", "native browser window registry is unavailable")));
    return;
  }
  base::ListValue pages;
  base::Value active_page_id;
  std::set<std::string, std::less<>> live_pages;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* browser) {
        if (!browser || !browser->GetTabStripModel()) {
          return true;
        }
        const auto bound_space =
            service_->registry()->GetSpaceForBrowserWindow(browser);
        if (!bound_space || *bound_space != local_space_id_) {
          return true;
        }
        TabStripModel* tabs = browser->GetTabStripModel();
        for (int index = 0; index < tabs->count(); ++index) {
          content::WebContents* web_contents = tabs->GetWebContentsAt(index);
          if (!web_contents) {
            continue;
          }
          const std::string page_id = PageId(web_contents);
          live_pages.insert(page_id);
          EnsurePageObserver(page_id, web_contents);
          const bool active = browser->IsActive() &&
                              tabs->GetActiveWebContents() == web_contents;
          pages.Append(
              PageSummary(page_id, web_contents, active, runtime_generation_));
          if (active) {
            active_page_id = base::Value(page_id);
          }
        }
        return true;
      });
  for (auto it = page_states_.begin(); it != page_states_.end();) {
    if (!live_pages.contains(it->first)) {
      it = page_states_.erase(it);
    } else {
      ++it;
    }
  }
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, command)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  base::DictValue result;
  result.Set("result", base::DictValue()
                           .Set("pages", std::move(pages))
                           .Set("activePageId", std::move(active_page_id)));
  std::move(callback).Run(base::ok(std::move(result)));
}

void NativePageRuntime::ExecuteSnapshot(Profile* profile,
                                        ParsedCommand command,
                                        std::string principal_id,
                                        Callback callback) {
  ResolvedPage page = FindPage(command.page_id);
  if (!page.web_contents || !page.state) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("REF_STALE", "native page is no longer open in this Space")));
    return;
  }
  const uint64_t document_generation = page.state->document_generation;
  if (command.expected_document_generation &&
      *command.expected_document_generation != document_generation) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("REF_STALE", "native page document generation is stale")));
    return;
  }
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, command)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  const base::TimeDelta timeout =
      std::min(kMaxSnapshotDuration, command.deadline - base::Time::Now());
  SnapshotBuilder::Callback taken = base::BindOnce(&NativePageRuntime::OnSnapshot, weak_factory_.GetWeakPtr(),
                     profile, std::move(command), std::move(principal_id),
                     page.page_id, document_generation, std::move(callback));
  TakeSnapshot(page.web_contents, timeout, std::move(taken));
}

void NativePageRuntime::ExecuteWait(Profile* profile,
                                    ParsedCommand command,
                                    std::string principal_id,
                                    Callback callback) {
  const std::string* condition = command.params.FindString("condition");
  if (!condition ||
      !(condition->starts_with("text:") || condition->starts_with("text="))) {
    std::move(callback).Run(base::unexpected(ErrorFor(
        "INVALID_ARGUMENT", "native page.wait_for supports text: conditions")));
    return;
  }
  std::string expected_text = condition->substr(5);
  base::TrimWhitespaceASCII(expected_text, base::TRIM_ALL, &expected_text);
  if (expected_text.empty() || expected_text.size() > 4096 ||
      std::any_of(expected_text.begin(), expected_text.end(), [](char c) {
        const unsigned char value = static_cast<unsigned char>(c);
        return value < 0x20 || value == 0x7f;
      })) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("INVALID_ARGUMENT", "native page.wait_for text is invalid")));
    return;
  }
  base::Time wait_deadline = command.deadline;
  if (const base::Value* timeout_value = command.params.Find("timeoutMs")) {
    const std::optional<uint64_t> timeout_ms = ReadSafeUnsigned(timeout_value);
    if (!timeout_ms || *timeout_ms == 0 || *timeout_ms > 120000) {
      std::move(callback).Run(base::unexpected(ErrorFor(
          "INVALID_ARGUMENT", "wait timeoutMs must be between 1 and 120000")));
      return;
    }
    wait_deadline =
        std::min(wait_deadline,
                 base::Time::Now() +
                     base::Milliseconds(static_cast<int64_t>(*timeout_ms)));
  }
  ResolvedPage page = FindPage(command.page_id);
  if (!page.web_contents || !page.state) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("REF_STALE", "native page is no longer open in this Space")));
    return;
  }
  const uint64_t document_generation = page.state->document_generation;
  if (command.expected_document_generation &&
      *command.expected_document_generation != document_generation) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("REF_STALE", "native page document generation is stale")));
    return;
  }
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, command)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  PollWait(profile, std::move(command), std::move(principal_id), page.page_id,
           document_generation, std::move(expected_text), wait_deadline,
           std::move(callback));
}

void NativePageRuntime::TakeSnapshot(content::WebContents* web_contents,
                                     base::TimeDelta timeout,
                                     SnapshotBuilder::Callback callback) {
  if (options_.take_snapshot) {
    options_.take_snapshot.Run(web_contents, kMaxSnapshotNodes,
                               std::move(callback));
    return;
  }
  snapshot_builder_.Request(
      web_contents, kMaxSnapshotNodes, timeout,
      SnapshotBuilder::CrossFramePolicy::kSameOriginDirectDescendants,
      std::move(callback),
      options_.truncate_large_snapshots ? SnapshotBuilder::Overflow::kTruncate
                                        : SnapshotBuilder::Overflow::kFail);
}

void NativePageRuntime::PollWait(Profile* profile,
                                 ParsedCommand command,
                                 std::string principal_id,
                                 std::string page_id,
                                 uint64_t document_generation,
                                 std::string expected_text,
                                 base::Time wait_deadline,
                                 Callback callback) {
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, command)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  ResolvedPage page = FindPage(page_id);
  if (!page.web_contents || !page.state ||
      page.state->document_generation != document_generation ||
      (command.expected_document_generation &&
       *command.expected_document_generation != document_generation)) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("REF_STALE", "native page changed while waiting")));
    return;
  }
  if (base::Time::Now() >= wait_deadline) {
    std::move(callback).Run(base::unexpected(ErrorFor(
        "DEADLINE_EXCEEDED", "native page wait condition deadline expired")));
    return;
  }
  const base::TimeDelta snapshot_timeout =
      std::min(base::Seconds(2), wait_deadline - base::Time::Now());
  if (snapshot_timeout < base::Milliseconds(1)) {
    std::move(callback).Run(base::unexpected(ErrorFor(
        "DEADLINE_EXCEEDED", "native page wait condition deadline expired")));
    return;
  }
  SnapshotBuilder::Callback taken = base::BindOnce(&NativePageRuntime::OnWaitSnapshot,
                     weak_factory_.GetWeakPtr(), profile, std::move(command),
                     std::move(principal_id), std::move(page_id),
                     document_generation, std::move(expected_text),
                     wait_deadline, std::move(callback));
  TakeSnapshot(page.web_contents, snapshot_timeout, std::move(taken));
}

void NativePageRuntime::OnWaitSnapshot(Profile* profile,
                                       ParsedCommand command,
                                       std::string principal_id,
                                       std::string page_id,
                                       uint64_t document_generation,
                                       std::string expected_text,
                                       base::Time wait_deadline,
                                       Callback callback,
                                       SnapshotBuilder::Result snapshot) {
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, command)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  ResolvedPage page = FindPage(page_id);
  if (!page.web_contents || !page.state ||
      page.state->document_generation != document_generation ||
      (command.expected_document_generation &&
       *command.expected_document_generation != document_generation)) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("REF_STALE", "native page changed while waiting")));
    return;
  }
  if (base::Time::Now() >= wait_deadline) {
    std::move(callback).Run(base::unexpected(ErrorFor(
        "DEADLINE_EXCEEDED", "native page wait condition deadline expired")));
    return;
  }
  if (!snapshot.has_value()) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("OUTCOME_UNKNOWN", snapshot.error().message)));
    return;
  }
  const SnapshotBuilder::Node* matched = nullptr;
  for (const SnapshotBuilder::Node& node : snapshot->nodes) {
    if (options_.match_text_substring
            ? node.name.find(expected_text) != std::string::npos ||
                  node.value.find(expected_text) != std::string::npos
            : node.name == expected_text || node.value == expected_text) {
      matched = &node;
      break;
    }
  }
  if (matched) {
    base::DictValue result;
    result.Set(
        "result",
        base::DictValue()
            .Set("matched", true)
            .Set("text", matched->name.empty() ? matched->value : matched->name)
            .Set("page", PageSummary(page_id, page.web_contents, page.active,
                                     runtime_generation_)));
    std::move(callback).Run(base::ok(std::move(result)));
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&NativePageRuntime::PollWait, weak_factory_.GetWeakPtr(),
                     profile, std::move(command), std::move(principal_id),
                     std::move(page_id), document_generation,
                     std::move(expected_text), wait_deadline,
                     std::move(callback)),
      base::Milliseconds(50));
}

void NativePageRuntime::OnSnapshot(Profile* profile,
                                   ParsedCommand command,
                                   std::string principal_id,
                                   std::string page_id,
                                   uint64_t document_generation,
                                   Callback callback,
                                   SnapshotBuilder::Result snapshot) {
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, command)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  ResolvedPage page = FindPage(page_id);
  if (!page.web_contents || !page.state ||
      page.state->document_generation != document_generation ||
      (command.expected_document_generation &&
       *command.expected_document_generation != document_generation)) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("REF_STALE", "native page changed during its AX snapshot")));
    return;
  }
  if (!snapshot.has_value()) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("INVALID_ARGUMENT", snapshot.error().message)));
    return;
  }

  base::ListValue nodes;
  for (const SnapshotBuilder::Node& node : snapshot->nodes) {
    base::ListValue children;
    for (int32_t child_id : node.child_ids) {
      children.Append(child_id);
    }
    base::DictValue node_value;
    node_value.Set("ref",
                   base::DictValue()
                       .Set("snapshotGeneration",
                            static_cast<int>(node.ref.snapshot_generation))
                       .Set("nodeId", node.ref.node_id));
    node_value.Set("role", ui::ToString(node.role));
    node_value.Set("name", node.name);
    node_value.Set("value", node.value);
    node_value.Set("childIds", std::move(children));
    if (!node.agent_ref.empty()) {
      node_value.Set("agentRef", node.agent_ref);
      if (!node.checked.empty()) {
        node_value.Set("checked", node.checked);
      }
      for (const auto& [name, set] :
           {std::pair{"selected", node.selected},
            std::pair{"disabled", node.disabled},
            std::pair{"readonly", node.readonly},
            std::pair{"required", node.required},
            std::pair{"invalid", node.invalid}}) {
        if (set) {
          node_value.Set(name, true);
        }
      }
      if (node.expanded) {
        node_value.Set("expanded", *node.expanded);
      }
      // Only an address an agent could open, and only a whole one.
      if (const GURL url(node.url);
          url.SchemeIsHTTPOrHTTPS() && node.url.size() <= 2000) {
        node_value.Set("href", node.url);
      }
    }
    nodes.Append(std::move(node_value));
  }
  base::DictValue snapshot_value;
  snapshot_value.Set("generation", static_cast<int>(snapshot->generation));
  snapshot_value.Set("rootId", snapshot->root_id);
  snapshot_value.Set(
      "crossFramePolicy",
      snapshot->cross_frame_policy ==
              SnapshotBuilder::CrossFramePolicy::kSameOriginDirectDescendants
          ? "same-origin-direct-descendants"
          : "all");
  snapshot_value.Set("nodes", std::move(nodes));
  if (options_.truncate_large_snapshots) {
    snapshot_value.Set("truncated", snapshot->truncated);
  }
  base::DictValue result;
  result.Set("result",
             base::DictValue()
                 .Set("page", PageSummary(page_id, page.web_contents,
                                          page.active, runtime_generation_))
                 .Set("snapshot", std::move(snapshot_value)));
  std::move(callback).Run(base::ok(std::move(result)));
}

void NativePageRuntime::ExecuteGoto(Profile* profile,
                                    ParsedCommand command,
                                    std::string principal_id,
                                    Callback callback) {
  const std::string* url_text = command.params.FindString("url");
  const GURL url(url_text ? *url_text : std::string());
  if (!url.is_valid() ||
      !(url.SchemeIsHTTPOrHTTPS() || url.spec() == "about:blank")) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("INVALID_ARGUMENT",
                 "native page.goto accepts only HTTP(S) or about:blank URLs")));
    return;
  }
  ResolvedPage page = FindPage(command.page_id);
  if (!page.web_contents || !page.state) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("REF_STALE", "native page is no longer open in this Space")));
    return;
  }
  if (command.expected_document_generation &&
      *command.expected_document_generation !=
          page.state->document_generation) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("REF_STALE", "native page document generation is stale")));
    return;
  }
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, command)) {
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  EnsurePageObserver(command.page_id, page.web_contents);
  const std::string page_id = command.page_id;
  PageObserver* observer = page_observers_.at(page_id).get();
  if (!observer->BeginNavigation(
          command.deadline,
          base::BindOnce(&NativePageRuntime::OnGoto, weak_factory_.GetWeakPtr(),
                         profile, std::move(command), std::move(principal_id),
                         page_id, std::move(callback)))) {
    std::move(callback).Run(base::unexpected(ErrorFor(
        "NOT_AUTHORIZED", "native page already has a pending navigation")));
    return;
  }
  base::WeakPtr<content::NavigationHandle> navigation =
      page.web_contents->GetController().LoadURL(
          url, content::Referrer(), ui::PAGE_TRANSITION_TYPED, std::string());
  if (!navigation) {
    observer->CancelNavigation();
    return;
  }
  observer->SetNavigationId(navigation->GetNavigationId());
}

void NativePageRuntime::OnGoto(Profile* profile,
                               ParsedCommand command,
                               std::string principal_id,
                               std::string page_id,
                               Callback callback,
                               bool committed) {
  if (!committed) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("OUTCOME_UNKNOWN",
                 "native navigation did not report a committed result")));
    return;
  }
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, command)) {
    error->code = "OUTCOME_UNKNOWN";
    error->message =
        "native navigation completed while Space authority was changing";
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  ResolvedPage page = FindPage(page_id);
  if (!page.web_contents || !page.state) {
    std::move(callback).Run(base::unexpected(
        ErrorFor("OUTCOME_UNKNOWN", "native page closed during navigation")));
    return;
  }
  if (std::optional<Error> error =
          ValidateAuthority(profile, principal_id, command)) {
    error->code = "OUTCOME_UNKNOWN";
    error->message = "native page navigation outcome is not safely reportable";
    std::move(callback).Run(base::unexpected(std::move(*error)));
    return;
  }
  base::DictValue result;
  result.Set("result", PageSummary(page_id, page.web_contents, page.active,
                                   runtime_generation_));
  std::move(callback).Run(base::ok(std::move(result)));
}

}  // namespace cloud_chrome::automation
