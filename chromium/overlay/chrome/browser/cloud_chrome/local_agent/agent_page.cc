// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_page.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "base/barrier_callback.h"
#include "base/functional/bind.h"
#include "base/memory/ref_counted.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/bind_post_task.h"
#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"
#include "chrome/browser/cloud_chrome/local_agent/local_agent_url_policy.h"
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"
#include "content/public/browser/document_user_data.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/navigation_throttle.h"
#include "content/public/browser/navigation_throttle_registry.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_frame_host_receiver_set.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_provider.h"
#include "ui/accessibility/ax_mode.h"
#include "ui/accessibility/ax_tree_id.h"
#include "ui/gfx/geometry/size.h"
#include "url/origin.h"

namespace cloud_chrome::local_agent {

namespace {

constexpr size_t kMaxSecretLength = 1024;

// The line to the renderer class of one document.
class AgentDocument : public content::DocumentUserData<AgentDocument> {
 public:
  ~AgentDocument() override = default;

  static mojom::AgentActions* Actions(content::RenderFrameHost* frame) {
    AgentDocument* document = GetOrCreateForCurrentDocument(frame);
    if (!document->actions_.is_bound() || !document->actions_.is_connected()) {
      document->actions_.reset();
      frame->GetRemoteAssociatedInterfaces()->GetInterface(
          &document->actions_);
    }
    return document->actions_.get();
  }

 private:
  friend class content::DocumentUserData<AgentDocument>;
  explicit AgentDocument(content::RenderFrameHost* frame)
      : content::DocumentUserData<AgentDocument>(frame) {}

  mojo::AssociatedRemote<mojom::AgentActions> actions_;

  DOCUMENT_USER_DATA_KEY_DECL();
};

DOCUMENT_USER_DATA_KEY_IMPL(AgentDocument);

// Takes what the frames of one tab report.
class SecretHost : public mojom::AgentSecretHost,
                   public content::WebContentsUserData<SecretHost> {
 public:
  ~SecretHost() override = default;

  void Bind(content::RenderFrameHost* frame,
            mojo::PendingAssociatedReceiver<mojom::AgentSecretHost> receiver) {
    receivers_.Bind(frame, std::move(receiver));
  }

  // mojom::AgentSecretHost:
  void PasswordTyped(const std::string& value) override {
    // Only in tabs of an agent is anything kept.
    AgentPage* page = AgentPage::FromWebContents(&GetWebContents());
    if (page && page->collecting() && value.size() <= kMaxSecretLength) {
      SecretHideList::Get().Add(page->profile(), Site(), value);
    }
  }
  void TooManyPasswords() override {
    AgentPage* page = AgentPage::FromWebContents(&GetWebContents());
    if (page && page->collecting()) {
      SecretHideList::Get().MarkFull(page->profile(), Site());
    }
  }

 private:
  friend class content::WebContentsUserData<SecretHost>;
  explicit SecretHost(content::WebContents* web_contents)
      : content::WebContentsUserData<SecretHost>(*web_contents),
        receivers_(web_contents, this) {}

  std::string Site() {
    return SecretHideList::SiteOf(
        receivers_.CurrentTargetFrame().GetLastCommittedOrigin());
  }

  content::RenderFrameHostReceiverSet<mojom::AgentSecretHost> receivers_;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(SecretHost);

}  // namespace

namespace {

class AgentNavigationThrottle : public content::NavigationThrottle {
 public:
  using content::NavigationThrottle::NavigationThrottle;

  ThrottleCheckResult WillStartRequest() override { return Check(); }
  ThrottleCheckResult WillRedirectRequest() override { return Check(); }
  const char* GetNameForLogging() override { return "AgentNavigationThrottle"; }

 private:
  ThrottleCheckResult Check() {
    content::WebContents* web_contents = navigation_handle()->GetWebContents();
    if (!IsOutOfReachUrl(navigation_handle()->GetURL()) ||
        !spaces::SpaceBrowserService::IsAgentHeldContents(web_contents)) {
      return PROCEED;
    }
    spaces::SpaceBrowserService::ReportAgentRefusal(
        web_contents, "not_for_agents", /*main_navigation=*/true);
    return CANCEL_AND_IGNORE;
  }

};

}  // namespace

void AddAgentNavigationThrottle(content::NavigationThrottleRegistry& registry) {
  if (registry.GetNavigationHandle().IsInPrimaryMainFrame()) {
    registry.AddThrottle(std::make_unique<AgentNavigationThrottle>(registry));
  }
}

FrameLook::FrameLook() = default;
FrameLook::FrameLook(FrameLook&&) = default;
FrameLook& FrameLook::operator=(FrameLook&&) = default;
FrameLook::~FrameLook() = default;

StitchedLook::StitchedLook() = default;
StitchedLook::StitchedLook(StitchedLook&&) = default;
StitchedLook& StitchedLook::operator=(StitchedLook&&) = default;
StitchedLook::~StitchedLook() = default;

std::string MakeElementRef(const std::string& document_token, int32_t node_id) {
  return document_token + "-" + base::NumberToString(node_id);
}

bool ParseElementRef(const std::string& ref,
                     std::string* document_token,
                     int32_t* node_id) {
  const size_t at = ref.rfind('-');
  int id = 0;
  if (at == std::string::npos || at == 0 ||
      !base::StringToInt(std::string_view(ref).substr(at + 1), &id) ||
      id <= 0) {
    return false;
  }
  *document_token = ref.substr(0, at);
  *node_id = id;
  return true;
}

namespace {

void Stitch(std::vector<FrameLook>& frames,
            size_t index,
            std::set<size_t>& used,
            int32_t& next_id,
            StitchedLook& out) {
  FrameLook& frame = frames[index];
  used.insert(index);
  const mojom::AgentFrameSnapshot& snapshot = *frame.snapshot;
  const std::set<int32_t> elements(snapshot.element_ids.begin(),
                                   snapshot.element_ids.end());
  const std::set<int32_t> agent_text(snapshot.agent_text_ids.begin(),
                                     snapshot.agent_text_ids.end());
  const std::set<int32_t> filled(snapshot.filled_ids.begin(),
                                 snapshot.filled_ids.end());
  std::map<int32_t, int32_t> ids;
  for (const ui::AXNodeData& node : snapshot.tree.nodes) {
    ids.emplace(node.id, next_id++);
  }
  for (const ui::AXNodeData& original : snapshot.tree.nodes) {
    ui::AXNodeData node = original;
    node.id = ids[original.id];
    node.child_ids.clear();
    for (int32_t child : original.child_ids) {
      if (const auto it = ids.find(child); it != ids.end()) {
        node.child_ids.push_back(it->second);
      }
    }
    if (elements.contains(original.id)) {
      out.refs[node.id] =
          MakeElementRef(frame.document_token, original.id);
    }
    if (agent_text.contains(original.id)) {
      out.agent_text.insert(node.id);
    }
    if (filled.contains(original.id)) {
      out.filled.insert(node.id);
    }
    if (original.id == snapshot.tree.root_id && out.tree.nodes.empty()) {
      out.tree.root_id = node.id;
    }
    const std::string child_tree =
        original.GetStringAttribute(ax::mojom::StringAttribute::kChildTreeId);
    const size_t at = out.tree.nodes.size();
    out.tree.nodes.push_back(std::move(node));
    if (child_tree.empty()) {
      continue;
    }
    for (size_t i = 0; i < frames.size(); ++i) {
      if (used.contains(i) || frames[i].tree_id != child_tree ||
          !frames[i].snapshot || frames[i].snapshot->tree.nodes.empty()) {
        continue;
      }
      const int32_t first = next_id;
      int32_t root = 0;
      int32_t offset = 0;
      for (const ui::AXNodeData& child : frames[i].snapshot->tree.nodes) {
        if (child.id == frames[i].snapshot->tree.root_id) {
          root = first + offset;
        }
        ++offset;
      }
      if (root) {
        out.tree.nodes[at].child_ids.push_back(root);
      }
      Stitch(frames, i, used, next_id, out);
      break;
    }
  }
}

}  // namespace

StitchedLook StitchLooks(std::vector<FrameLook> frames) {
  StitchedLook out;
  if (frames.empty() || !frames[0].snapshot) {
    return out;
  }
  std::set<size_t> used;
  int32_t next_id = 1;
  Stitch(frames, 0, used, next_id, out);
  return out;
}

namespace {

bool IsOption(const ui::AXNodeData& node) {
  return node.role == ax::mojom::Role::kMenuListOption ||
         node.role == ax::mojom::Role::kListBoxOption;
}

bool IsEmptyWrapper(const ui::AXNodeData& node) {
  if (node.HasState(ax::mojom::State::kProtected) ||
      !node.GetStringAttribute(ax::mojom::StringAttribute::kName).empty() ||
      !node.GetStringAttribute(ax::mojom::StringAttribute::kValue).empty() ||
      !node.GetStringAttribute(ax::mojom::StringAttribute::kChildTreeId)
           .empty()) {
    return false;
  }
  return node.role == ax::mojom::Role::kGenericContainer ||
         node.role == ax::mojom::Role::kNone;
}

}  // namespace

void PruneForAgent(ui::AXTreeUpdate& tree) {
  std::map<int32_t, size_t> at;
  int32_t last_id = 0;
  for (size_t i = 0; i < tree.nodes.size(); ++i) {
    at[tree.nodes[i].id] = i;
    last_id = std::max(last_id, tree.nodes[i].id);
  }
  std::set<int32_t> dropped;
  // The line that says how many options were left out, by their list.
  std::map<int32_t, ui::AXNodeData> more;
  for (ui::AXNodeData& list : tree.nodes) {
    size_t options = 0;
    size_t left_out = 0;
    std::vector<int32_t> kept;
    for (int32_t child : list.child_ids) {
      const auto found = at.find(child);
      if (found != at.end() && IsOption(tree.nodes[found->second]) &&
          ++options > kMaxListedOptions &&
          !tree.nodes[found->second].GetBoolAttribute(
              ax::mojom::BoolAttribute::kSelected)) {
        dropped.insert(child);
        ++left_out;
        continue;
      }
      kept.push_back(child);
    }
    if (!left_out) {
      continue;
    }
    ui::AXNodeData line;
    line.id = ++last_id;
    line.role = ax::mojom::Role::kStaticText;
    line.AddStringAttribute(
        ax::mojom::StringAttribute::kName,
        base::NumberToString(left_out) +
            " more options, not listed; select_option finds them by label");
    kept.push_back(line.id);
    list.child_ids = std::move(kept);
    more.emplace(line.id, std::move(line));
  }
  // What was dropped goes with all it holds. Parents come before children.
  for (const ui::AXNodeData& node : tree.nodes) {
    if (dropped.contains(node.id)) {
      dropped.insert(node.child_ids.begin(), node.child_ids.end());
    }
  }
  // Each node's children, with those of an empty wrapper in its place. Children
  // come after parents, so from the end they are already done.
  std::map<int32_t, std::vector<int32_t>> lifted;
  for (size_t i = tree.nodes.size(); i > 0; --i) {
    ui::AXNodeData& node = tree.nodes[i - 1];
    std::vector<int32_t> children;
    for (int32_t child : node.child_ids) {
      if (const auto it = lifted.find(child); it != lifted.end()) {
        children.insert(children.end(), it->second.begin(), it->second.end());
      } else {
        children.push_back(child);
      }
    }
    node.child_ids = std::move(children);
    if (node.id != tree.root_id && IsEmptyWrapper(node)) {
      lifted[node.id] = node.child_ids;
    }
  }
  std::vector<ui::AXNodeData> nodes;
  for (ui::AXNodeData& node : tree.nodes) {
    if (dropped.contains(node.id) || lifted.contains(node.id)) {
      continue;
    }
    std::vector<ui::AXNodeData> after;
    for (int32_t child : node.child_ids) {
      if (const auto it = more.find(child); it != more.end()) {
        after.push_back(it->second);
      }
    }
    nodes.push_back(std::move(node));
    std::move(after.begin(), after.end(), std::back_inserter(nodes));
  }
  tree.nodes = std::move(nodes);
}

// static
AgentPage* AgentPage::Attach(content::WebContents* web_contents,
                             const std::string& profile) {
  CreateForWebContents(web_contents, profile);
  AgentPage* page = FromWebContents(web_contents);
  page->profile_ = profile;
  page->SetCollecting(true);
  SecretHideList::MarkTab(web_contents, profile);
  return page;
}

// static
void AgentPage::BindSecretHost(
    content::RenderFrameHost* frame,
    mojo::PendingAssociatedReceiver<mojom::AgentSecretHost> receiver) {
  content::WebContents* web_contents =
      content::WebContents::FromRenderFrameHost(frame);
  if (!web_contents) {
    return;
  }
  SecretHost::CreateForWebContents(web_contents);
  SecretHost::FromWebContents(web_contents)->Bind(frame, std::move(receiver));
}

AgentPage::AgentPage(content::WebContents* web_contents, std::string profile)
    : content::WebContentsObserver(web_contents),
      content::WebContentsUserData<AgentPage>(*web_contents),
      profile_(std::move(profile)) {
  generations_.insert(CurrentGeneration());
}

AgentPage::~AgentPage() = default;

uint64_t AgentPage::CurrentGeneration() const {
  // As the page runtime counts them.
  content::NavigationEntry* entry =
      web_contents()->GetController().GetLastCommittedEntry();
  return entry ? static_cast<uint64_t>(entry->GetUniqueID()) : 1;
}

bool AgentPage::IsOfThisDocument(uint64_t generation) const {
  return generation == CurrentGeneration() || generations_.contains(generation);
}

void AgentPage::DidFinishNavigation(content::NavigationHandle* navigation) {
  navigations_.erase(navigation->GetNavigationId());
  if (!navigation->HasCommitted()) {
    return;
  }
  if (navigation->IsInPrimaryMainFrame()) {
    if (!navigation->IsSameDocument()) {
      generations_.clear();
    }
    generations_.insert(CurrentGeneration());
  }
  if (navigation->IsSameDocument()) {
    return;
  }
  if (navigation->IsServedFromBackForwardCache() &&
      navigation->IsInPrimaryMainFrame()) {
    // A page come back keeps what it was told when it left.
    navigation->GetRenderFrameHost()->ForEachRenderFrameHost(
        [this](content::RenderFrameHost* frame) { Tell(frame); });
    return;
  }
  Tell(navigation->GetRenderFrameHost());
}

void AgentPage::Tell(content::RenderFrameHost* frame) {
  if (!frame->IsRenderFrameLive()) {
    return;
  }
  mojom::AgentActions* actions = AgentDocument::Actions(frame);
  actions->SetFocusEmulation(held_);
  actions->SetCollectSecrets(collecting_);
}

void AgentPage::RenderFrameCreated(content::RenderFrameHost* frame) {
  // A frame made by script may never navigate. One still to be committed is
  // told when it is.
  if (frame->IsActive()) {
    Tell(frame);
  }
}

void AgentPage::DidStartNavigation(content::NavigationHandle* navigation) {
  if (navigation->IsInPrimaryMainFrame() && !navigation->IsSameDocument()) {
    navigations_.insert(navigation->GetNavigationId());
  }
}

void AgentPage::SetCollecting(bool collecting) {
  if (collecting == collecting_) {
    return;
  }
  collecting_ = collecting;
  if (web_contents()->IsBeingDestroyed()) {
    return;
  }
  web_contents()->GetPrimaryMainFrame()->ForEachRenderFrameHost(
      [this](content::RenderFrameHost* frame) {
        if (frame->IsRenderFrameLive()) {
          AgentDocument::Actions(frame)->SetCollectSecrets(collecting_);
        }
      });
}

std::vector<content::RenderFrameHost*> AgentPage::Frames() const {
  std::vector<content::RenderFrameHost*> frames;
  content::RenderFrameHost* main = web_contents()->GetPrimaryMainFrame();
  main->ForEachRenderFrameHostWithAction(
      [&](content::RenderFrameHost* frame) {
        if (frame != main &&
            (frame->IsFencedFrameRoot() ||
             frame->GetSiteInstance() != main->GetSiteInstance() ||
             !main->GetLastCommittedOrigin().IsSameOriginWith(
                 frame->GetLastCommittedOrigin()))) {
          return content::RenderFrameHost::FrameIterationAction::kSkipChildren;
        }
        if (frame->IsRenderFrameLive()) {
          frames.push_back(frame);
        }
        return content::RenderFrameHost::FrameIterationAction::kContinue;
      });
  return frames;
}

content::RenderFrameHost* AgentPage::FrameOfDocument(
    const std::string& token) const {
  for (content::RenderFrameHost* frame : Frames()) {
    if (frame->GetDocumentToken().ToString() == token) {
      return frame;
    }
  }
  return nullptr;
}

void AgentPage::SetHeld(bool held) {
  if (held == held_) {
    return;
  }
  held_ = held;
  if (held) {
    capture_ = web_contents()->IncrementCapturerCount(
        gfx::Size(), /*stay_hidden=*/false, /*stay_awake=*/false,
        /*is_activity=*/false);
  } else {
    capture_.RunAndReset();
  }
  // Every frame: each local root has a focus of its own.
  web_contents()->GetPrimaryMainFrame()->ForEachRenderFrameHost(
      [held](content::RenderFrameHost* frame) {
        if (frame->IsRenderFrameLive()) {
          AgentDocument::Actions(frame)->SetFocusEmulation(held);
        }
      });
}

void AgentPage::Cancel() {
  web_contents()->GetPrimaryMainFrame()->ForEachRenderFrameHost(
      [](content::RenderFrameHost* frame) {
        if (frame->IsRenderFrameLive()) {
          AgentDocument::Actions(frame)->Cancel();
        }
      });
}

void AgentPage::FillSecrets(
    content::RenderFrameHost* frame,
    const std::string& document_token,
    std::vector<mojom::AgentSecretFieldPtr> fields,
    base::OnceCallback<void(const std::string& failure, bool input_sent)>
        callback) {
  AgentDocument::Actions(frame)->FillSecrets(
      document_token, std::move(fields),
      mojo::WrapCallbackWithDefaultInvokeIfNotRun(
          base::BindPostTaskToCurrentDefault(std::move(callback)),
          std::string("gone"), true));
}

void AgentPage::InspectFields(
    content::RenderFrameHost* frame,
    const std::vector<int32_t>& nodes,
    base::OnceCallback<void(std::vector<mojom::AgentFieldFactsPtr>)>
        callback) {
  AgentDocument::Actions(frame)->InspectFields(
      nodes, mojo::WrapCallbackWithDefaultInvokeIfNotRun(
                 base::BindPostTaskToCurrentDefault(std::move(callback)),
                 std::vector<mojom::AgentFieldFactsPtr>()));
}

void AgentPage::ClearFilledSecrets() {
  web_contents()->GetPrimaryMainFrame()->ForEachRenderFrameHost(
      [](content::RenderFrameHost* frame) {
        if (frame->IsRenderFrameLive()) {
          AgentDocument::Actions(frame)->ClearFilledSecrets();
        }
      });
}

void AgentPage::AddSecrets(const std::vector<std::string>& values,
                           bool overflow) {
  const std::string site = SecretHideList::SiteOfPage(web_contents());
  if (overflow) {
    SecretHideList::Get().MarkFull(profile_, site);
  }
  for (const std::string& value : values) {
    if (value.size() <= kMaxSecretLength) {
      SecretHideList::Get().Add(profile_, site, value);
    }
  }
}

void AgentPage::TakeTypedSecrets(base::OnceClosure done) {
  using Typed = std::pair<std::vector<std::string>, bool>;
  const std::vector<content::RenderFrameHost*> frames = Frames();
  auto barrier = base::BarrierCallback<Typed>(
      frames.size(),
      base::BindOnce(
          [](base::WeakPtr<AgentPage> page, base::OnceClosure done,
             std::vector<Typed> all) {
            if (page && !page->web_contents()->IsBeingDestroyed()) {
              for (const Typed& typed : all) {
                page->AddSecrets(typed.first, typed.second);
              }
            }
            std::move(done).Run();
          },
          weak_factory_.GetWeakPtr(), std::move(done)));
  for (content::RenderFrameHost* frame : frames) {
    AgentDocument::Actions(frame)->TakeTypedSecrets(
        mojo::WrapCallbackWithDefaultInvokeIfNotRun(
            base::BindPostTaskToCurrentDefault(
                base::OnceCallback<void(const std::vector<std::string>&, bool)>(
                    base::BindOnce(
                        [](base::RepeatingCallback<void(Typed)> barrier,
                           const std::vector<std::string>& values,
                           bool overflow) {
                          barrier.Run({values, overflow});
                        },
                        barrier))),
            std::vector<std::string>(), false));
  }
}

void AgentPage::Look(size_t max_nodes,
                     automation::SnapshotBuilder::Callback callback) {
  const std::vector<content::RenderFrameHost*> frames = Frames();
  if (frames.empty()) {
    std::move(callback).Run(base::unexpected(automation::SnapshotBuilder::Error{
        .code = automation::SnapshotBuilder::ErrorCode::kNullWebContents,
        .message = "The tab has no frame to read"}));
    return;
  }
  // Frames answer in any order; the main frame must come first.
  auto barrier = base::BarrierCallback<std::pair<size_t, FrameLook>>(
      frames.size(),
      base::BindOnce(
          [](base::WeakPtr<AgentPage> page, size_t max_nodes,
             automation::SnapshotBuilder::Callback callback,
             std::vector<std::pair<size_t, FrameLook>> all) {
            std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) {
              return a.first < b.first;
            });
            std::vector<FrameLook> frames;
            for (auto& [index, look] : all) {
              frames.push_back(std::move(look));
            }
            // The tab may have closed before the frames answered.
            if (!page || page->web_contents()->IsBeingDestroyed()) {
              std::move(callback).Run(
                  base::unexpected(automation::SnapshotBuilder::Error{
                      .code = automation::SnapshotBuilder::ErrorCode::
                          kNullWebContents,
                      .message = "The tab has closed"}));
              return;
            }
            page->OnLook(max_nodes, std::move(frames), std::move(callback));
          },
          weak_factory_.GetWeakPtr(), max_nodes, std::move(callback)));
  ui::AXMode mode = ui::kAXModeComplete;
  mode.set_mode(ui::AXMode::kInlineTextBoxes, false);
  for (size_t i = 0; i < frames.size(); ++i) {
    content::RenderFrameHost* frame = frames[i];
    FrameLook look;
    look.document_token = frame->GetDocumentToken().ToString();
    if (frame->GetEmbeddingToken()) {
      look.tree_id =
          ui::AXTreeID::FromToken(*frame->GetEmbeddingToken()).ToString();
    }
    AgentDocument::Actions(frame)->Snapshot(
        automation::SnapshotBuilder::kMaxNodes, mode,
        mojo::WrapCallbackWithDefaultInvokeIfNotRun(
            base::BindPostTaskToCurrentDefault(base::BindOnce(
                [](base::RepeatingCallback<void(std::pair<size_t, FrameLook>)>
                       barrier,
                   size_t index, FrameLook look,
                   mojom::AgentFrameSnapshotPtr snapshot) {
                  look.snapshot = std::move(snapshot);
                  barrier.Run({index, std::move(look)});
                },
                barrier, i, std::move(look))),
            mojom::AgentFrameSnapshotPtr()));
  }
}

void AgentPage::OnLook(size_t max_nodes,
                       std::vector<FrameLook> frames,
                       automation::SnapshotBuilder::Callback callback) {
  password_field_ = false;
  for (const FrameLook& frame : frames) {
    if (frame.snapshot) {
      password_field_ |= frame.snapshot->has_password_field;
      AddSecrets(frame.snapshot->typed_secrets,
                 frame.snapshot->secrets_overflow);
    }
  }
  StitchedLook look = StitchLooks(std::move(frames));
  // Before anything is cut or compared, so that neither answers a guess.
  const std::string site = SecretHideList::SiteOfPage(web_contents());
  for (ui::AXNodeData& node : look.tree.nodes) {
    if (look.agent_text.contains(node.id)) {
      continue;
    }
    for (const auto attribute : {ax::mojom::StringAttribute::kName,
                                 ax::mojom::StringAttribute::kValue,
                                 ax::mojom::StringAttribute::kUrl}) {
      if (!node.HasStringAttribute(attribute)) {
        continue;
      }
      std::string text = node.GetStringAttribute(attribute);
      SecretHideList::Get().Hide(
          profile_, site, text,
          attribute == ax::mojom::StringAttribute::kValue);
      node.RemoveStringAttribute(attribute);
      node.AddStringAttribute(attribute, text);
    }
  }
  PruneForAgent(look.tree);
  automation::SnapshotBuilder::Result result =
      automation::SnapshotBuilder::BuildForTesting(
          look.tree, next_look_++, max_nodes,
          automation::SnapshotBuilder::CrossFramePolicy::
              kSameOriginDirectDescendants,
          automation::SnapshotBuilder::Overflow::kTruncate);
  names_.clear();
  if (result.has_value()) {
    for (automation::SnapshotBuilder::Node& node : result->nodes) {
      if (const auto it = look.refs.find(node.ref.node_id);
          it != look.refs.end()) {
        node.agent_ref = it->second;
      }
      if (look.filled.contains(node.ref.node_id)) {
        node.value = SecretHideList::kHidden;
      }
      if (!node.agent_ref.empty() && !node.name.empty()) {
        names_[node.agent_ref] = node.name;
      }
    }
  }
  std::move(callback).Run(std::move(result));
}

std::string AgentPage::NameOf(const std::string& ref) const {
  const auto it = names_.find(ref);
  return it == names_.end() ? std::string() : it->second;
}

void AgentPage::Act(
    content::RenderFrameHost* frame,
    mojom::AgentActionPtr action,
    base::OnceCallback<void(mojom::AgentActionResultPtr)> callback) {
  // Never from inside the frame's destruction, where a default answer starts.
  AgentDocument::Actions(frame)->Act(
      std::move(action),
      mojo::WrapCallbackWithDefaultInvokeIfNotRun(
          base::BindPostTaskToCurrentDefault(std::move(callback)), nullptr));
}

WEB_CONTENTS_USER_DATA_KEY_IMPL(AgentPage);

}  // namespace cloud_chrome::local_agent
