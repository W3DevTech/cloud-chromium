// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_PAGE_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_PAGE_H_

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/weak_ptr.h"
#include "chrome/browser/cloud_chrome/automation/snapshot_builder.h"
#include "chrome/common/cloud_chrome/agent_actions.mojom.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "ui/accessibility/ax_tree_update.h"

namespace content {
class NavigationThrottleRegistry;
class RenderFrameHost;
}

namespace cloud_chrome::local_agent {

// What one frame gave of a look.
struct FrameLook {
  FrameLook();
  FrameLook(FrameLook&&);
  FrameLook& operator=(FrameLook&&);
  ~FrameLook();

  std::string document_token;
  // As the frame's parent names it.
  std::string tree_id;
  mojom::AgentFrameSnapshotPtr snapshot;
};

// The frames of one tab as one tree in reading order, the first being the main
// frame, with a ref for every node that can be named.
struct StitchedLook {
  StitchedLook();
  StitchedLook(StitchedLook&&);
  StitchedLook& operator=(StitchedLook&&);
  ~StitchedLook();

  ui::AXTreeUpdate tree;
  std::map<int32_t, std::string> refs;
  // Nodes that show what the agent itself typed.
  std::set<int32_t> agent_text;
  // Password fields that are not empty.
  std::set<int32_t> filled;
};
StitchedLook StitchLooks(std::vector<FrameLook> frames);

// Takes out of a look what names nothing and takes up room: wrappers without a
// name, and all but the first of a long list's options, so that the end of a
// page is not cut for them.
void PruneForAgent(ui::AXTreeUpdate& tree);
// How many options of one select list a look keeps, beside the chosen one.
inline constexpr size_t kMaxListedOptions = 60;

// Keeps a tab an agent holds off the pages no agent gets to, however it was
// sent there: a click, a script or a redirect.
void AddAgentNavigationThrottle(content::NavigationThrottleRegistry& registry);

std::string MakeElementRef(const std::string& document_token, int32_t node_id);
bool ParseElementRef(const std::string& ref,
                     std::string* document_token,
                     int32_t* node_id);

// A tab of an agent's Space: how the local agent reads it and acts on it.
class AgentPage final : public content::WebContentsObserver,
                        public content::WebContentsUserData<AgentPage> {
 public:
  ~AgentPage() override;

  // `profile` names the list of secrets the tab belongs to.
  static AgentPage* Attach(content::WebContents* web_contents,
                           const std::string& profile);

  // Where a frame reports what was typed into a password field.
  static void BindSecretHost(
      content::RenderFrameHost* frame,
      mojo::PendingAssociatedReceiver<mojom::AgentSecretHost> receiver);

  const std::string& profile() const { return profile_; }

  // Frames keep and report what is typed into password fields only while their
  // tab is in an agent's Space. On from Attach().
  void SetCollecting(bool collecting);
  bool collecting() const { return collecting_; }
  // The tab is on its way to another document: what it shows is the old one.
  bool navigating() const { return !navigations_.empty(); }

  // While held, the page behaves as if it were in front, so that lists open on
  // focus and fields are checked on blur.
  void SetHeld(bool held);
  bool held() const { return held_; }
  // Stops whatever a frame is doing for the agent, at once.
  void Cancel();
  // Puts secrets into the fields of one frame. `failure` empty: they all took
  // their value.
  void FillSecrets(
      content::RenderFrameHost* frame,
      const std::string& document_token,
      std::vector<mojom::AgentSecretFieldPtr> fields,
      base::OnceCallback<void(const std::string& failure, bool input_sent)>
          callback);
  // One answer for each node, or none when the frame went away.
  void InspectFields(
      content::RenderFrameHost* frame,
      const std::vector<int32_t>& nodes,
      base::OnceCallback<void(std::vector<mojom::AgentFieldFactsPtr>)>
          callback);
  // Empties the filled fields that were not sent.
  void ClearFilledSecrets();
  // Whether the last look showed a field that is or was a password field.
  bool last_look_had_password_field() const { return password_field_; }
  // Asks every frame what the person typed.
  void TakeTypedSecrets(base::OnceClosure done);

  // True for a generation of the document the tab shows now: a change of
  // address within the document does not make refs stale.
  bool IsOfThisDocument(uint64_t generation) const;

  // The frames the agent reads and acts in: the main frame and frames of its
  // origin, which is what a look covers.
  std::vector<content::RenderFrameHost*> Frames() const;
  content::RenderFrameHost* FrameOfDocument(const std::string& token) const;

  void Look(size_t max_nodes, automation::SnapshotBuilder::Callback callback);
  // What the last look called `ref`, with secrets already hidden. Empty when it
  // did not have it.
  std::string NameOf(const std::string& ref) const;
  // `callback` gets null when the frame went away without an answer.
  void Act(content::RenderFrameHost* frame,
           mojom::AgentActionPtr action,
           base::OnceCallback<void(mojom::AgentActionResultPtr)> callback);

 private:
  friend class content::WebContentsUserData<AgentPage>;
  AgentPage(content::WebContents* web_contents, std::string profile);

  // content::WebContentsObserver:
  void RenderFrameCreated(content::RenderFrameHost* frame) override;
  void DidStartNavigation(content::NavigationHandle* navigation) override;
  void DidFinishNavigation(content::NavigationHandle* navigation) override;

  void OnLook(size_t max_nodes, std::vector<FrameLook> frames,
              automation::SnapshotBuilder::Callback callback);
  void AddSecrets(const std::vector<std::string>& values, bool overflow);
  // What a frame has to be told about this tab.
  void Tell(content::RenderFrameHost* frame);
  uint64_t CurrentGeneration() const;

  std::string profile_;
  bool held_ = false;
  bool collecting_ = false;
  bool password_field_ = false;
  std::set<int64_t> navigations_;
  base::ScopedClosureRunner capture_;
  std::set<uint64_t> generations_;
  uint64_t next_look_ = 1;
  // By ref, of the last look.
  std::map<std::string, std::string> names_;
  base::WeakPtrFactory<AgentPage> weak_factory_{this};

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_PAGE_H_
