// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_RENDERER_CLOUD_CHROME_AGENT_ACTIONS_H_
#define CHROME_RENDERER_CLOUD_CHROME_AGENT_ACTIONS_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "chrome/common/cloud_chrome/agent_actions.mojom.h"
#include "content/public/renderer/render_frame_observer.h"
#include "mojo/public/cpp/bindings/associated_receiver.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "third_party/blink/public/web/web_element.h"
#include "ui/gfx/geometry/point_f.h"

namespace blink {
class WebFrameWidget;
}

namespace cloud_chrome {

// Reads and acts on one frame for a local agent. Events are real input events
// sent to the frame's local root from inside the renderer, which works in a
// window that was never shown. Nothing typed or read here is logged.
class AgentActions final : public content::RenderFrameObserver,
                           public mojom::AgentActions {
 public:
  // Owns itself until the frame is gone.
  static void Create(content::RenderFrame* render_frame);

  AgentActions(const AgentActions&) = delete;
  AgentActions& operator=(const AgentActions&) = delete;

  // mojom::AgentActions:
  void Snapshot(uint32_t max_nodes,
                const ui::AXMode& mode,
                SnapshotCallback callback) override;
  void Act(mojom::AgentActionPtr action, ActCallback callback) override;
  void FillSecrets(const std::string& document_token,
                   std::vector<mojom::AgentSecretFieldPtr> fields,
                   FillSecretsCallback callback) override;
  void InspectFields(const std::vector<int32_t>& node_ids,
                     InspectFieldsCallback callback) override;
  void ClearFilledSecrets() override;
  void Cancel() override;
  void SetFocusEmulation(bool enabled) override;
  void SetCollectSecrets(bool enabled) override;
  void TakeTypedSecrets(TakeTypedSecretsCallback callback) override;

 private:
  explicit AgentActions(content::RenderFrame* render_frame);
  ~AgentActions() override;

  // content::RenderFrameObserver:
  void OnDestruct() override;
  void FocusedElementChanged(const blink::WebElement& element) override;
  void WillSubmitForm(const blink::WebFormElement& form) override;

  void Bind(mojo::PendingAssociatedReceiver<mojom::AgentActions> receiver);

  blink::WebFrameWidget* Widget() const;
  blink::WebElement Target() const;

  // Where a press would land on the target, or why it cannot be pressed.
  std::optional<gfx::PointF> ClickPoint(std::string* failure);
  bool IsHit(const gfx::PointF& point) const;
  // Whether what lies there belongs to a frame of another site, which the agent
  // can neither read nor click: a cookie notice, most of the time.
  bool IsUnderAnotherSitesFrame(const gfx::PointF& point) const;
  void Click(base::OnceClosure done);
  void Press(base::OnceClosure done);
  void ReleaseThen(base::OnceClosure done);
  void Release();

  // The element with that node id, when it is one of this document.
  blink::WebElement Element(int32_t node_id) const;
  // Why `field` must not get `wanted`; empty when it may.
  std::string Refuse(const blink::WebElement& field,
                     const mojom::AgentSecretField& wanted) const;
  // Whether the field holds what must not be edited: a filled secret, or a
  // password the agent did not type.
  bool HoldsSecret(const blink::WebElement& field) const;

  void Fill();
  // Whether keys sent now would reach the target.
  bool TargetHasFocus() const;
  // A page may put another field in the place of the one named, as search boxes
  // do that load when they are first used, and move the focus there. Makes that
  // one the target.
  bool FollowReplacedField();
  // Whether the target can take keys now, or what replaced it. When neither is
  // there yet, `step` runs again a little later, a few times.
  bool ReadyForKeys(void (AgentActions::*step)(), bool* waits);
  void TypeFocused();
  void TypeNext();
  void FinishFill();
  void Select();
  void PressKey();
  void Scroll();
  void SendKey(const std::u16string& key, int windows_key_code,
               const std::string& code, bool shift, const std::u16string& text);

  void Fail(const std::string& reason);
  void Finish();
  // Runs `step` later. Bind it to `action_factory_` so that Cancel drops it.
  void Later(base::TimeDelta delay, base::OnceClosure step);

  // Remembers what a password field holds that the agent did not put there.
  void NoteSecret(const blink::WebElement& element, bool tell_browser);

  mojo::AssociatedReceiver<mojom::AgentActions> receiver_{this};
  mojo::AssociatedRemote<mojom::AgentSecretHost> host_;

  // The running action.
  mojom::AgentActionPtr action_;
  mojom::AgentActionResultPtr result_;
  ActCallback done_;
  blink::WebElement target_;
  // The element with focus, to read it when it loses it.
  blink::WebElement last_focused_;
  gfx::PointF point_;
  bool button_down_ = false;
  std::u16string text_;
  size_t typed_ = 0;
  int waits_for_field_ = 0;

  // Every node that is or was a password field. A node never leaves the set.
  std::set<int32_t> password_nodes_;
  // What the agent itself put into one, which is no secret to it.
  std::map<int32_t, std::u16string> agent_values_;
  // Every field the browser filled a password or a code into, codes in plain
  // text fields among them. A node never leaves the set.
  std::set<int32_t> secret_nodes_;
  // What was filled into it, to know whether it is still there.
  std::map<int32_t, std::u16string> filled_values_;
  // Fields of a form that was sent: they are not emptied any more.
  std::set<int32_t> sent_nodes_;
  std::set<std::string> typed_secrets_;
  bool collect_secrets_ = false;
  bool secrets_overflow_ = false;

  // Cancelled with the action.
  base::WeakPtrFactory<AgentActions> action_factory_{this};
  base::WeakPtrFactory<AgentActions> weak_factory_{this};
};

}  // namespace cloud_chrome

#endif  // CHROME_RENDERER_CLOUD_CHROME_AGENT_ACTIONS_H_
