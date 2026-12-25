// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_NATIVE_PAGE_RUNTIME_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_NATIVE_PAGE_RUNTIME_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/automation/snapshot_builder.h"

class Profile;

namespace content {
class NavigationHandle;
class WebContents;
}  // namespace content

namespace cloud_chrome::spaces {
class SpaceBrowserService;
}  // namespace cloud_chrome::spaces

namespace cloud_chrome::automation {

// Executes a deliberately small product page surface inside the real native
// profile bound to one Space. It never accepts a DevTools target or browser
// profile path from the command envelope.
class NativePageRuntime final {
 public:
  struct Error {
    std::string code;
    std::string message;
  };

  using Result = base::expected<base::DictValue, Error>;
  using Callback = base::OnceCallback<void(Result)>;

  struct TransferSource {
    std::string page_id;
    std::string title;
    std::string url;
    uint64_t tab_generation = 0;
    std::string document_identity;
  };

  // Both are off for the signed-in path.
  struct Options {
    // A page with too many nodes gives its first nodes and `truncated` instead
    // of an error.
    bool truncate_large_snapshots = false;
    // page.wait_for matches text contained in a node, not only all of it.
    bool match_text_substring = false;
    // Takes the look in place of the accessibility snapshot of the tab. The
    // local agent's gives refs and leaves secrets out.
    base::RepeatingCallback<void(content::WebContents*,
                                 size_t max_nodes,
                                 SnapshotBuilder::Callback)>
        take_snapshot = {};
  };

  // The id under which the tab `web_contents` of a Space is named in commands.
  static std::string PageIdFor(std::string_view local_space_id,
                               content::WebContents* web_contents);

  NativePageRuntime(base::WeakPtr<spaces::SpaceBrowserService> service,
                    std::string local_space_id,
                    std::string product_space_id,
                    std::string channel_token,
                    std::string profile_ref,
                    uint64_t runtime_generation,
                    Options options = {false, false, {}});
  NativePageRuntime(const NativePageRuntime&) = delete;
  NativePageRuntime& operator=(const NativePageRuntime&) = delete;
  ~NativePageRuntime();

  void Execute(Profile* profile,
               std::string principal_id,
               base::DictValue command,
               Callback callback);

  // Browser-owned transfer operations are deliberately separate from Execute,
  // so public agent commands cannot read or close tabs through this surface.
  base::expected<std::vector<TransferSource>, Error> ListTransferSources(
      Profile* profile,
      std::string_view principal_id,
      uint64_t expected_epoch);
  base::expected<base::DictValue, Error> SnapshotTransferSource(
      Profile* profile,
      std::string_view principal_id,
      uint64_t expected_epoch,
      std::string_view page_id,
      uint64_t expected_tab_generation,
      std::string_view expected_document_identity,
      std::string_view expected_url);
  void CloseTransferSourceIfUnchanged(
      Profile* profile,
      std::string_view principal_id,
      uint64_t expected_epoch,
      std::string_view page_id,
      uint64_t expected_tab_generation,
      std::string_view expected_document_identity,
      std::string_view expected_url,
      base::Time command_deadline,
      Callback callback,
      base::RepeatingClosure on_confirmed_closed);

 private:
  class PageObserver;

  struct PageState {
    uint64_t document_generation = 1;
    int last_navigation_entry_id = 0;
    std::string last_url;
    bool initialized = false;
  };

  struct ResolvedPage {
    raw_ptr<content::WebContents> web_contents = nullptr;
    std::string page_id;
    raw_ptr<PageState> state = nullptr;
    bool active = false;
  };

  struct ParsedCommand {
    std::string request_id;
    std::string space_id;
    std::string method;
    std::string page_id;
    uint64_t expected_epoch = 0;
    uint64_t expected_runtime_generation = 0;
    std::optional<uint64_t> expected_document_generation;
    base::Time deadline;
    base::DictValue params;
  };

  static base::expected<ParsedCommand, Error> ParseCommand(
      base::DictValue command,
      base::Time now);
  std::optional<Error> ValidateAuthority(Profile* profile,
                                         std::string_view principal_id,
                                         const ParsedCommand& command) const;
  std::optional<Error> ValidateHumanTransferAuthority(
      Profile* profile,
      std::string_view principal_id,
      uint64_t expected_epoch) const;
  std::string PageId(content::WebContents* web_contents) const;
  ResolvedPage FindPage(std::string_view page_id);
  PageState& SyncPageState(std::string_view page_id,
                           content::WebContents* web_contents);
  void EnsurePageObserver(std::string page_id,
                          content::WebContents* web_contents);
  void OnDocumentNavigation(std::string_view page_id,
                            content::WebContents* web_contents);
  void OnPageDestroyed(std::string page_id);
  void RemovePageObserver(std::string page_id);
  void OnTransferSourceCloseFinished(
      Profile* profile,
      std::string principal_id,
      uint64_t expected_epoch,
      Callback callback,
      std::optional<Error> close_error);
  base::DictValue PageSummary(std::string_view page_id,
                              content::WebContents* web_contents,
                              bool active,
                              uint64_t runtime_generation);
  void ExecuteList(Profile* profile,
                   const ParsedCommand& command,
                   std::string principal_id,
                   Callback callback);
  void ExecuteSnapshot(Profile* profile,
                       ParsedCommand command,
                       std::string principal_id,
                       Callback callback);
  void ExecuteGoto(Profile* profile,
                   ParsedCommand command,
                   std::string principal_id,
                   Callback callback);
  void ExecuteWait(Profile* profile,
                   ParsedCommand command,
                   std::string principal_id,
                   Callback callback);
  void TakeSnapshot(content::WebContents* web_contents,
                    base::TimeDelta timeout,
                    SnapshotBuilder::Callback callback);
  void PollWait(Profile* profile,
                ParsedCommand command,
                std::string principal_id,
                std::string page_id,
                uint64_t document_generation,
                std::string expected_text,
                base::Time wait_deadline,
                Callback callback);
  void OnWaitSnapshot(Profile* profile,
                      ParsedCommand command,
                      std::string principal_id,
                      std::string page_id,
                      uint64_t document_generation,
                      std::string expected_text,
                      base::Time wait_deadline,
                      Callback callback,
                      SnapshotBuilder::Result snapshot);
  void OnSnapshot(Profile* profile,
                  ParsedCommand command,
                  std::string principal_id,
                  std::string page_id,
                  uint64_t document_generation,
                  Callback callback,
                  SnapshotBuilder::Result snapshot);
  void OnGoto(Profile* profile,
              ParsedCommand command,
              std::string principal_id,
              std::string page_id,
              Callback callback,
              bool committed);

  base::WeakPtr<spaces::SpaceBrowserService> service_;
  const std::string local_space_id_;
  const std::string product_space_id_;
  const std::string channel_token_;
  const std::string profile_ref_;
  const uint64_t runtime_generation_;
  const Options options_;
  SnapshotBuilder snapshot_builder_;
  std::map<std::string, PageState, std::less<>> page_states_;
  std::map<std::string, std::unique_ptr<PageObserver>, std::less<>>
      page_observers_;
  base::WeakPtrFactory<NativePageRuntime> weak_factory_{this};
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_NATIVE_PAGE_RUNTIME_H_
