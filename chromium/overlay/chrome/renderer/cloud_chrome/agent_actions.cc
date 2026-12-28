// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/renderer/cloud_chrome/agent_actions.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/i18n/char_iterator.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "content/public/renderer/render_frame.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_provider.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_registry.h"
#include "third_party/blink/public/common/input/web_coalesced_input_event.h"
#include "third_party/blink/public/common/input/web_keyboard_event.h"
#include "third_party/blink/public/common/input/web_mouse_event.h"
#include "third_party/blink/public/platform/web_input_event_result.h"
#include "third_party/blink/public/platform/web_security_origin.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/web/web_document.h"
#include "third_party/blink/public/web/web_element_collection.h"
#include "third_party/blink/public/web/web_form_control_element.h"
#include "third_party/blink/public/web/web_form_element.h"
#include "third_party/blink/public/web/web_frame.h"
#include "third_party/blink/public/web/web_frame_widget.h"
#include "third_party/blink/public/web/web_hit_test_result.h"
#include "third_party/blink/public/web/web_input_element.h"
#include "third_party/blink/public/web/web_label_element.h"
#include "third_party/blink/public/web/web_local_frame.h"
#include "third_party/blink/public/web/web_option_element.h"
#include "third_party/blink/public/web/web_select_element.h"
#include "third_party/blink/public/web/web_view.h"
#include "ui/accessibility/ax_tree_update.h"
#include "ui/events/base_event_utils.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/events/keycodes/dom/dom_key.h"
#include "ui/events/keycodes/dom/keycode_converter.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/latency/latency_info.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_constants.h"

namespace cloud_chrome {

namespace {

using blink::WebElement;
using blink::WebInputEvent;
using blink::mojom::FormControlType;

// Longer texts go in as one edit.
constexpr size_t kMaxKeyedCharacters = 200;
constexpr base::TimeDelta kPressDelay = base::Milliseconds(5);
constexpr base::TimeDelta kKeyDelay = base::Milliseconds(1);
// For the field that replaces the one named to get the focus.
constexpr base::TimeDelta kReplacementDelay = base::Milliseconds(25);
constexpr int kMaxReplacementWaits = 20;
// What one frame keeps of typed passwords. A page can fill its own password
// fields, so this is also how often it can make the frame report one.
constexpr size_t kMaxTypedSecrets = 100;
constexpr size_t kMaxSecretLength = 1024;
// How much of what is visible one scroll moves.
constexpr float kScrollFraction = 0.85f;

struct Key {
  const char* name;
  const char* key;
  const char* code;
  int windows_key_code;
  const char* text;
};

constexpr Key kKeys[] = {
    {"Tab", "Tab", "Tab", ui::VKEY_TAB, ""},
    {"Shift+Tab", "Tab", "Tab", ui::VKEY_TAB, ""},
    {"Enter", "Enter", "Enter", ui::VKEY_RETURN, "\r"},
    {"Space", " ", "Space", ui::VKEY_SPACE, " "},
    {"Escape", "Escape", "Escape", ui::VKEY_ESCAPE, ""},
    {"Backspace", "Backspace", "Backspace", ui::VKEY_BACK, ""},
    {"Delete", "Delete", "Delete", ui::VKEY_DELETE, ""},
    {"ArrowUp", "ArrowUp", "ArrowUp", ui::VKEY_UP, ""},
    {"ArrowDown", "ArrowDown", "ArrowDown", ui::VKEY_DOWN, ""},
    {"ArrowLeft", "ArrowLeft", "ArrowLeft", ui::VKEY_LEFT, ""},
    {"ArrowRight", "ArrowRight", "ArrowRight", ui::VKEY_RIGHT, ""},
    {"Home", "Home", "Home", ui::VKEY_HOME, ""},
    {"End", "End", "End", ui::VKEY_END, ""},
    {"PageUp", "PageUp", "PageUp", ui::VKEY_PRIOR, ""},
    {"PageDown", "PageDown", "PageDown", ui::VKEY_NEXT, ""},
};

FormControlType ControlType(const WebElement& element) {
  return element.DynamicTo<blink::WebFormControlElement>().FormControlType();
}

bool IsControl(const WebElement& element) {
  return !element.DynamicTo<blink::WebFormControlElement>().IsNull();
}

bool IsInput(const WebElement& element, FormControlType type) {
  return IsControl(element) && ControlType(element) == type;
}

// True also for a field that was a password field and is shown as text now.
bool IsPasswordField(const WebElement& element) {
  return IsControl(element) &&
         element.To<blink::WebFormControlElement>()
                 .FormControlTypeForAutofill() ==
             FormControlType::kInputPassword;
}

// A field a text can be typed into.
bool IsTextField(const WebElement& element) {
  if (!IsControl(element)) {
    return element.IsEditable() || element.IsContentEditable();
  }
  switch (ControlType(element)) {
    case FormControlType::kTextArea:
    case FormControlType::kInputText:
    case FormControlType::kInputSearch:
    case FormControlType::kInputEmail:
    case FormControlType::kInputUrl:
    case FormControlType::kInputTelephone:
    case FormControlType::kInputNumber:
    case FormControlType::kInputPassword:
      return true;
    default:
      return false;
  }
}

// Set as a whole, without opening the picker or dragging.
bool IsSetField(const WebElement& element) {
  if (!IsControl(element)) {
    return false;
  }
  switch (ControlType(element)) {
    case FormControlType::kInputDate:
    case FormControlType::kInputDatetimeLocal:
    case FormControlType::kInputMonth:
    case FormControlType::kInputWeek:
    case FormControlType::kInputTime:
    case FormControlType::kInputColor:
    case FormControlType::kInputRange:
      return true;
    default:
      return false;
  }
}

bool IsDisabled(const WebElement& element) {
  if (IsControl(element) &&
      !element.To<blink::WebFormControlElement>().IsEnabled()) {
    return true;
  }
  const auto reason = element.InteractionDisallowedReason(/*check_aria=*/false);
  return reason == blink::WebElementInteractionDisallowedReason::kDisabled ||
         reason == blink::WebElementInteractionDisallowedReason::kInert;
}

std::u16string FieldText(const WebElement& element) {
  if (IsControl(element)) {
    return element.To<blink::WebFormControlElement>().Value().Utf16();
  }
  return element.TextContent().Utf16();
}

// Every <input> of the document, those in shadow trees among them.
std::vector<WebElement> Inputs(const blink::WebDocument& document) {
  std::vector<WebElement> inputs;
  // Not by recursion: a page can nest without end.
  std::vector<blink::WebNode> left = {document};
  while (!left.empty()) {
    const blink::WebNode node = left.back();
    left.pop_back();
    WebElement element = node.DynamicTo<WebElement>();
    if (!element.IsNull()) {
      if (element.HasHTMLTagName("input")) {
        inputs.push_back(element);
        continue;
      }
      const blink::WebNode shadow = element.OpenOrClosedShadowRoot();
      if (!shadow.IsNull()) {
        left.push_back(shadow);
      }
    }
    for (blink::WebNode child = node.FirstChild(); !child.IsNull();
         child = child.NextSibling()) {
      left.push_back(child);
    }
  }
  return inputs;
}

int MaxLength(const WebElement& element) {
  int length = 0;
  return base::StringToInt(element.GetAttribute("maxlength").Utf8(), &length) &&
                 length >= 0
             ? length
             : -1;
}

bool HasAutocomplete(const WebElement& element, std::string_view token) {
  const std::string value =
      base::ToLowerASCII(element.GetAttribute("autocomplete").Utf8());
  return std::ranges::contains(
      base::SplitStringPiece(value, base::kWhitespaceASCII,
                             base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY),
      token);
}

// Where the form around the field sends, or nothing without a form.
GURL FormAction(const WebElement& element) {
  if (!IsControl(element)) {
    return GURL();
  }
  blink::WebFormElement form =
      element.To<blink::WebFormControlElement>().GetOwningFormForAutofill();
  if (form.IsNull()) {
    return GURL();
  }
  const blink::WebDocument document = element.GetDocument();
  const blink::WebString action = form.Action();
  return action.IsEmpty() ? GURL(document.Url())
                          : GURL(document.CompleteURL(action));
}

}  // namespace

// static
void AgentActions::Create(content::RenderFrame* render_frame) {
  new AgentActions(render_frame);
}

AgentActions::AgentActions(content::RenderFrame* render_frame)
    : content::RenderFrameObserver(render_frame) {
  render_frame->GetAssociatedInterfaceRegistry()
      ->AddInterface<mojom::AgentActions>(base::BindRepeating(
          &AgentActions::Bind, weak_factory_.GetWeakPtr()));
}

AgentActions::~AgentActions() = default;

void AgentActions::OnDestruct() {
  // A running action has no one to answer. With the pipe closed first, its
  // callback may be dropped, and the browser hears that the frame is gone.
  receiver_.reset();
  delete this;
}

void AgentActions::Bind(
    mojo::PendingAssociatedReceiver<mojom::AgentActions> receiver) {
  receiver_.reset();
  receiver_.Bind(std::move(receiver));
}

blink::WebFrameWidget* AgentActions::Widget() const {
  blink::WebLocalFrame* frame = render_frame()->GetWebFrame();
  return frame ? frame->LocalRoot()->FrameWidget() : nullptr;
}

WebElement AgentActions::Target() const {
  blink::WebNode node = blink::WebNode::FromDomNodeId(action_->node_id);
  if (node.IsNull() || !node.IsConnected()) {
    return WebElement();
  }
  if (node.IsTextNode()) {
    node = node.ParentNode();
  }
  WebElement element = node.DynamicTo<WebElement>();
  // The id must name a node of this frame's document.
  if (element.IsNull() ||
      element.GetDocument() !=
          render_frame()->GetWebFrame()->GetDocument()) {
    return WebElement();
  }
  return element;
}

void AgentActions::Snapshot(uint32_t max_nodes,
                            const ui::AXMode& mode,
                            SnapshotCallback callback) {
  auto snapshot = mojom::AgentFrameSnapshot::New();
  blink::WebDocument document = render_frame()->GetWebFrame()->GetDocument();
  ui::AXTreeUpdate& tree = snapshot->tree;
  document.SnapshotAccessibilityTree(max_nodes, base::Seconds(2), &tree, mode);

  // Password fields, the ones shown as text among them, leave no value and no
  // text behind. Parents come before their children.
  std::set<int32_t> hidden;
  std::set<int32_t> agent_text;
  for (ui::AXNodeData& node : tree.nodes) {
    bool protect = hidden.contains(node.id);
    bool filled = false;
    blink::WebNode dom = blink::WebNode::FromDomNodeId(node.id);
    if (!dom.IsNull() && (dom.IsElementNode() || dom.IsTextNode())) {
      snapshot->element_ids.push_back(node.id);
      WebElement element = dom.DynamicTo<WebElement>();
      if (!element.IsNull() &&
          (password_nodes_.contains(node.id) || IsPasswordField(element))) {
        password_nodes_.insert(node.id);
        NoteSecret(element, /*tell_browser=*/false);
        protect = true;
        snapshot->has_password_field = true;
      }
      if (!element.IsNull() && secret_nodes_.contains(node.id)) {
        protect = true;
      }
      if (protect && !element.IsNull()) {
        filled = !FieldText(element).empty();
      }
      // A field that holds just what the agent typed, and the text in it.
      const auto own = element.IsNull() ? agent_values_.end()
                                        : agent_values_.find(node.id);
      if (own != agent_values_.end() && FieldText(element) == own->second) {
        agent_text.insert(node.id);
      }
    }
    if (agent_text.contains(node.id)) {
      agent_text.insert(node.child_ids.begin(), node.child_ids.end());
      snapshot->agent_text_ids.push_back(node.id);
    }
    if (!protect) {
      continue;
    }
    hidden.insert(node.child_ids.begin(), node.child_ids.end());
    node.RemoveStringAttribute(ax::mojom::StringAttribute::kValue);
    if (filled) {
      // That there is something in it, so that it is not typed over.
      snapshot->filled_ids.push_back(node.id);
    }
    if (dom.IsNull() || !dom.IsElementNode()) {
      node.RemoveStringAttribute(ax::mojom::StringAttribute::kName);
    }
  }
  snapshot->typed_secrets.assign(typed_secrets_.begin(), typed_secrets_.end());
  snapshot->secrets_overflow = secrets_overflow_;
  std::move(callback).Run(std::move(snapshot));
}

void AgentActions::NoteSecret(const WebElement& element, bool tell_browser) {
  if (element.IsNull() || !IsPasswordField(element)) {
    return;
  }
  const int32_t id = element.GetDomNodeId();
  password_nodes_.insert(id);
  const std::u16string value = FieldText(element);
  auto own = agent_values_.find(id);
  if (value.empty() || (own != agent_values_.end() && own->second == value)) {
    return;
  }
  const std::string secret = base::UTF16ToUTF8(value);
  if (secret.size() > kMaxSecretLength || typed_secrets_.contains(secret)) {
    return;
  }
  const bool full = typed_secrets_.size() >= kMaxTypedSecrets;
  if (full && secrets_overflow_) {
    return;
  }
  if (full) {
    secrets_overflow_ = true;
  } else {
    typed_secrets_.insert(secret);
  }
  if (!tell_browser) {
    return;
  }
  if (!host_) {
    render_frame()->GetRemoteAssociatedInterfaces()->GetInterface(&host_);
  }
  if (full) {
    host_->TooManyPasswords();
  } else {
    host_->PasswordTyped(secret);
  }
}

void AgentActions::FocusedElementChanged(const WebElement& element) {
  // The field the person left, and the one they came to.
  if (collect_secrets_) {
    NoteSecret(last_focused_, /*tell_browser=*/true);
  }
  last_focused_ = element;
}

void AgentActions::WillSubmitForm(const blink::WebFormElement& form) {
  // What is on its way is not emptied when the agent leaves.
  for (const blink::WebFormControlElement& control :
       form.GetFormControlElements()) {
    sent_nodes_.insert(control.GetDomNodeId());
  }
  if (!collect_secrets_) {
    return;
  }
  for (const blink::WebFormControlElement& control :
       form.GetFormControlElements()) {
    NoteSecret(control, /*tell_browser=*/true);
  }
}

void AgentActions::TakeTypedSecrets(TakeTypedSecretsCallback callback) {
  blink::WebDocument document = render_frame()->GetWebFrame()->GetDocument();
  for (const WebElement& element : Inputs(document)) {
    NoteSecret(element, /*tell_browser=*/false);
  }
  std::move(callback).Run(std::vector<std::string>(typed_secrets_.begin(),
                                                   typed_secrets_.end()),
                          secrets_overflow_);
}

void AgentActions::SetCollectSecrets(bool enabled) {
  collect_secrets_ = enabled;
  if (!enabled) {
    typed_secrets_.clear();
    secrets_overflow_ = false;
  }
}

void AgentActions::SetFocusEmulation(bool enabled) {
  blink::WebLocalFrame* frame = render_frame()->GetWebFrame();
  if (frame && frame->View()) {
    frame->View()->SetAgentFocusEmulation(enabled);
  }
}

WebElement AgentActions::Element(int32_t node_id) const {
  blink::WebNode node = blink::WebNode::FromDomNodeId(node_id);
  if (node.IsNull() || !node.IsConnected()) {
    return WebElement();
  }
  WebElement element = node.DynamicTo<WebElement>();
  if (element.IsNull() ||
      element.GetDocument() !=
          render_frame()->GetWebFrame()->GetDocument()) {
    return WebElement();
  }
  return element;
}

std::string AgentActions::Refuse(const WebElement& field,
                                 const mojom::AgentSecretField& wanted) const {
  if (field.IsNull()) {
    return "gone";
  }
  if (!IsControl(field) || !field.HasHTMLTagName("input")) {
    return "wrong_field";
  }
  if (IsDisabled(field)) {
    return "disabled";
  }
  if (field.To<blink::WebFormControlElement>().IsReadOnly()) {
    return "wrong_field";
  }
  const FormControlType type = ControlType(field);
  const bool plain = type == FormControlType::kInputText ||
                     type == FormControlType::kInputEmail ||
                     type == FormControlType::kInputTelephone;
  const bool was_password =
      password_nodes_.contains(field.GetDomNodeId()) || IsPasswordField(field);
  switch (wanted.kind) {
    case mojom::AgentSecretKind::kPassword:
      // The type it has now: one shown as text is not filled.
      if (type != FormControlType::kInputPassword) {
        return was_password ? "shown_as_text" : "wrong_field";
      }
      if (wanted.saved && HasAutocomplete(field, "new-password")) {
        return "wrong_field";
      }
      break;
    case mojom::AgentSecretKind::kUsername:
      // A customer number field is one too, as the check before the card says.
      if ((!plain && type != FormControlType::kInputNumber) || was_password) {
        return "wrong_field";
      }
      break;
    case mojom::AgentSecretKind::kCode:
      if (!plain && type != FormControlType::kInputNumber &&
          type != FormControlType::kInputPassword) {
        return "wrong_field";
      }
      break;
  }
  const int max_length = MaxLength(field);
  if (max_length >= 0 &&
      base::UTF8ToUTF16(wanted.value).size() >
          static_cast<size_t>(max_length)) {
    return "wrong_field";
  }
  const GURL action = FormAction(field);
  if (!action.is_empty() &&
      url::Origin::Create(action) !=
          url::Origin::Create(GURL(field.GetDocument().Url()))) {
    return "not_secure";
  }
  return std::string();
}

void AgentActions::FillSecrets(const std::string& document_token,
                               std::vector<mojom::AgentSecretFieldPtr> wanted,
                               FillSecretsCallback callback) {
  // The frame may have gone on to another document since the browser looked.
  if (render_frame()->GetWebFrame()->GetDocument().Token().ToString() !=
      document_token) {
    std::move(callback).Run("gone", false);
    return;
  }
  std::vector<WebElement> fields;
  std::set<int32_t> targets;
  for (const mojom::AgentSecretFieldPtr& each : wanted) {
    WebElement field = Element(each->node_id);
    if (!field.IsNull()) {
      field.ScrollIntoViewIfNeeded();
    }
    std::string failure = Refuse(field, *each);
    if (failure.empty() && field.VisibleBoundsInWidget().IsEmpty()) {
      failure = "not_visible";
    }
    if (failure.empty() && !targets.insert(each->node_id).second) {
      failure = "wrong_field";
    }
    if (!failure.empty()) {
      std::move(callback).Run(failure, false);
      return;
    }
    fields.push_back(field);
  }
  // Agent text beside a secret, in a field that is or was a password field,
  // could be compared with it one letter at a time.
  for (const auto& [id, text] : agent_values_) {
    const WebElement other = Element(id);
    if (!targets.contains(id) && password_nodes_.contains(id) &&
        !other.IsNull() && !text.empty() && FieldText(other) == text) {
      std::move(callback).Run("secret_in_form", false);
      return;
    }
  }
  base::WeakPtr<AgentActions> alive = weak_factory_.GetWeakPtr();
  for (size_t i = 0; i < wanted.size(); ++i) {
    const mojom::AgentSecretField& each = *wanted[i];
    const std::u16string text = base::UTF8ToUTF16(each.value);
    // An earlier field's handler may have changed this one.
    std::string failure = Refuse(fields[i], each);
    if (failure.empty()) {
      // Before the value is there: its own handlers must not run first.
      if (each.kind != mojom::AgentSecretKind::kUsername) {
        secret_nodes_.insert(each.node_id);
        filled_values_[each.node_id] = text;
        agent_values_.erase(each.node_id);
        sent_nodes_.erase(each.node_id);
      }
      if (each.kind == mojom::AgentSecretKind::kPassword) {
        password_nodes_.insert(each.node_id);
      }
      auto control = fields[i].To<blink::WebFormControlElement>();
      control.SetAutofillValue(blink::WebString::FromUtf16(text));
      if (!alive) {
        return;
      }
      if (control.Value().Utf16() != text) {
        failure = "wrong_field";
      }
    }
    if (!failure.empty()) {
      for (size_t done = 0; done <= i; ++done) {
        if (!fields[done].IsConnected()) {
          continue;
        }
        fields[done].To<blink::WebFormControlElement>().SetValue(
            blink::WebString(), /*send_events=*/true);
        if (!alive) {
          return;
        }
        filled_values_.erase(wanted[done]->node_id);
      }
      std::move(callback).Run(failure, true);
      return;
    }
  }
  std::move(callback).Run(std::string(), true);
}

void AgentActions::InspectFields(const std::vector<int32_t>& node_ids,
                                 InspectFieldsCallback callback) {
  std::vector<mojom::AgentFieldFactsPtr> all;
  for (int32_t id : node_ids) {
    auto facts = mojom::AgentFieldFacts::New();
    facts->max_length = -1;
    WebElement field = Element(id);
    if (!field.IsNull() && IsControl(field) && field.HasHTMLTagName("input")) {
      field.ScrollIntoViewIfNeeded();
      const FormControlType type = ControlType(field);
      facts->found = true;
      facts->password = type == FormControlType::kInputPassword;
      facts->was_password =
          password_nodes_.contains(id) || IsPasswordField(field);
      facts->text = type == FormControlType::kInputText ||
                    type == FormControlType::kInputEmail ||
                    type == FormControlType::kInputTelephone ||
                    type == FormControlType::kInputNumber;
      facts->visible = !field.VisibleBoundsInWidget().IsEmpty();
      facts->editable =
          !IsDisabled(field) &&
          !field.To<blink::WebFormControlElement>().IsReadOnly();
      facts->new_password = HasAutocomplete(field, "new-password");
      if (HasAutocomplete(field, "current-password")) {
        blink::WebFormElement form =
            field.To<blink::WebFormControlElement>().GetOwningFormForAutofill();
        facts->old_beside_new =
            !form.IsNull() &&
            std::ranges::any_of(
                form.GetFormControlElements(),
                [](const blink::WebFormControlElement& other) {
                  return HasAutocomplete(other, "new-password");
                });
      }
      facts->one_time_code = HasAutocomplete(field, "one-time-code");
      facts->max_length = MaxLength(field);
      const GURL action = FormAction(field);
      facts->form_action = action.is_valid() ? action.spec() : std::string();
    }
    all.push_back(std::move(facts));
  }
  std::move(callback).Run(std::move(all));
}

void AgentActions::ClearFilledSecrets() {
  const std::map<int32_t, std::u16string> filled = std::move(filled_values_);
  filled_values_.clear();
  base::WeakPtr<AgentActions> alive = weak_factory_.GetWeakPtr();
  for (const auto& [id, value] : filled) {
    WebElement field = Element(id);
    if (!field.IsNull() && !sent_nodes_.contains(id) && IsControl(field) &&
        FieldText(field) == value) {
      field.To<blink::WebFormControlElement>().SetValue(blink::WebString(),
                                                        /*send_events=*/true);
      if (!alive) {
        return;
      }
    }
  }
}

bool AgentActions::HoldsSecret(const WebElement& field) const {
  if (field.IsNull() || !IsControl(field)) {
    return false;
  }
  const std::u16string value = FieldText(field);
  if (value.empty()) {
    return false;
  }
  const int32_t id = field.GetDomNodeId();
  if (filled_values_.contains(id)) {
    return true;
  }
  if (!IsPasswordField(field) && !password_nodes_.contains(id)) {
    return false;
  }
  const auto own = agent_values_.find(id);
  return own == agent_values_.end() || own->second != value;
}

void AgentActions::Act(mojom::AgentActionPtr action, ActCallback callback) {
  if (done_) {
    Cancel();
  }
  action_ = std::move(action);
  result_ = mojom::AgentActionResult::New();
  done_ = std::move(callback);
  target_ = WebElement();
  typed_ = 0;
  waits_for_field_ = 0;
  if (action_->node_id) {
    target_ = Target();
    if (target_.IsNull()) {
      Fail("gone");
      return;
    }
  }
  switch (action_->kind) {
    case mojom::AgentActionKind::kClick: {
      if (target_.IsNull()) {
        Fail("not_found");
      } else if (IsInput(target_, FormControlType::kInputFile)) {
        Fail("file_needed");
      } else if (IsInput(target_, FormControlType::kSelectOne) ||
                 IsInput(target_, FormControlType::kSelectMultiple) ||
                 target_.HasHTMLTagName("option")) {
        // A click would open a real window.
        Fail("wrong_field");
      } else {
        Click(base::BindOnce(&AgentActions::Finish,
                             action_factory_.GetWeakPtr()));
      }
      return;
    }
    case mojom::AgentActionKind::kFill:
      Fill();
      return;
    case mojom::AgentActionKind::kSelect:
      Select();
      return;
    case mojom::AgentActionKind::kPress:
      PressKey();
      return;
    case mojom::AgentActionKind::kScroll:
      Scroll();
      return;
  }
}

void AgentActions::Cancel() {
  action_factory_.InvalidateWeakPtrs();
  if (!done_) {
    return;
  }
  // The release runs the page, which may remove this frame.
  base::WeakPtr<AgentActions> alive = weak_factory_.GetWeakPtr();
  Release();
  if (!alive || !done_) {
    return;
  }
  result_->cancelled = true;
  Finish();
}

void AgentActions::Fail(const std::string& reason) {
  result_->failure = reason;
  Finish();
}

void AgentActions::Finish() {
  action_factory_.InvalidateWeakPtrs();
  action_.reset();
  target_ = WebElement();
  text_.clear();
  if (done_) {
    std::move(done_).Run(std::move(result_));
  }
}

void AgentActions::Later(base::TimeDelta delay, base::OnceClosure step) {
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, std::move(step), delay);
}

std::optional<gfx::PointF> AgentActions::ClickPoint(std::string* failure) {
  target_.ScrollIntoViewIfNeeded();
  const gfx::Rect visible = target_.VisibleBoundsInWidget();
  if (visible.IsEmpty()) {
    *failure = "not_visible";
    return std::nullopt;
  }
  // A link over two lines has two boxes, and their middle is neither.
  for (gfx::Rect rect : target_.ClientRectsInWidget()) {
    rect.Intersect(visible);
    if (!rect.IsEmpty()) {
      return gfx::PointF(rect.CenterPoint());
    }
  }
  return gfx::PointF(visible.CenterPoint());
}

bool AgentActions::IsHit(const gfx::PointF& point) const {
  blink::WebFrameWidget* widget = Widget();
  if (!widget) {
    return false;
  }
  blink::WebNode hit = widget->HitTestResultAt(point).GetNode();
  if (hit.IsNull()) {
    return false;
  }
  if (target_.ContainsViaFlatTree(&hit)) {
    return true;
  }
  // A label over its field is how that field is meant to be clicked.
  for (blink::WebNode node = hit; !node.IsNull(); node = node.ParentNode()) {
    blink::WebLabelElement label = node.DynamicTo<blink::WebLabelElement>();
    if (!label.IsNull()) {
      return label.CorrespondingControl() == target_;
    }
  }
  return false;
}

bool AgentActions::IsUnderAnotherSitesFrame(const gfx::PointF& point) const {
  blink::WebFrameWidget* widget = Widget();
  const blink::WebNode hit =
      widget ? widget->HitTestResultAt(point).GetNode() : blink::WebNode();
  if (hit.IsNull()) {
    return false;
  }
  if (!target_.GetDocument().GetSecurityOrigin().CanAccess(
          hit.GetDocument().GetSecurityOrigin())) {
    return true;
  }
  // One in another process is only known by its element.
  const blink::WebFrame* frame = blink::WebFrame::FromFrameOwnerElement(hit);
  return frame && frame->IsWebRemoteFrame();
}

void AgentActions::Click(base::OnceClosure done) {
  if (IsDisabled(target_)) {
    Fail("disabled");
    return;
  }
  std::string failure;
  std::optional<gfx::PointF> point = ClickPoint(&failure);
  blink::WebFrameWidget* widget = Widget();
  if (!point || !widget) {
    Fail(failure.empty() ? "not_visible" : failure);
    return;
  }
  point_ = *point;

  // The pointer arrives first, so that what opens on hover is open.
  blink::WebMouseEvent move(WebInputEvent::Type::kMouseMove,
                            WebInputEvent::kNoModifiers, ui::EventTimeForNow());
  move.button = blink::WebMouseEvent::Button::kNoButton;
  move.SetPositionInWidget(point_);
  move.SetPositionInScreen(
      point_ + gfx::Vector2dF(widget->ViewRect().OffsetFromOrigin()));
  base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
  widget->HandleInputEvent(
      blink::WebCoalescedInputEvent(move, ui::LatencyInfo()));
  if (!alive) {
    return;
  }
  Later(kPressDelay,
        base::BindOnce(&AgentActions::Press, alive, std::move(done)));
}

void AgentActions::Press(base::OnceClosure done) {
  // Checked and pressed in one task: nothing of the page runs between.
  std::string failure;
  blink::WebFrameWidget* widget = Widget();
  if (!target_.IsConnected() || !widget) {
    Fail("gone");
    return;
  }
  if (IsDisabled(target_)) {
    Fail("disabled");
    return;
  }
  if (!IsHit(point_)) {
    // Hovering may have moved it.
    std::optional<gfx::PointF> point = ClickPoint(&failure);
    if (!point || !IsHit(*point)) {
      Fail(!point ? failure
           : IsUnderAnotherSitesFrame(*point) ? "obscured_by_frame"
                                              : "obscured");
      return;
    }
    point_ = *point;
  }
  blink::WebMouseEvent down(WebInputEvent::Type::kMouseDown,
                            WebInputEvent::kNoModifiers, ui::EventTimeForNow());
  down.button = blink::WebMouseEvent::Button::kLeft;
  down.click_count = 1;
  down.SetPositionInWidget(point_);
  down.SetPositionInScreen(
      point_ + gfx::Vector2dF(widget->ViewRect().OffsetFromOrigin()));
  down.UpdateEventModifiersToMatchButton();
  button_down_ = true;
  result_->input_sent = true;
  base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
  widget->HandleInputEvent(
      blink::WebCoalescedInputEvent(down, ui::LatencyInfo()));
  if (!alive) {
    return;
  }
  Later(kPressDelay, base::BindOnce(&AgentActions::ReleaseThen, alive,
                                    std::move(done)));
}

void AgentActions::ReleaseThen(base::OnceClosure done) {
  base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
  Release();
  // The page may have cancelled the action from its handler.
  if (alive) {
    std::move(done).Run();
  }
}

void AgentActions::Release() {
  if (!button_down_) {
    return;
  }
  button_down_ = false;
  blink::WebFrameWidget* widget = Widget();
  if (!widget) {
    return;
  }
  blink::WebMouseEvent up(WebInputEvent::Type::kMouseUp,
                          WebInputEvent::kNoModifiers, ui::EventTimeForNow());
  up.button = blink::WebMouseEvent::Button::kLeft;
  up.click_count = 1;
  up.SetPositionInWidget(point_);
  up.SetPositionInScreen(
      point_ + gfx::Vector2dF(widget->ViewRect().OffsetFromOrigin()));
  up.UpdateEventModifiersToMatchButton();
  widget->HandleInputEvent(
      blink::WebCoalescedInputEvent(up, ui::LatencyInfo()));
}

void AgentActions::Fill() {
  if (target_.IsNull()) {
    Fail("not_found");
    return;
  }
  if (IsInput(target_, FormControlType::kInputFile)) {
    Fail("file_needed");
    return;
  }
  const bool set = IsSetField(target_);
  if (!set && !IsTextField(target_)) {
    Fail("not_editable");
    return;
  }
  if (IsDisabled(target_)) {
    Fail("disabled");
    return;
  }
  if (IsControl(target_) &&
      target_.To<blink::WebFormControlElement>().IsReadOnly()) {
    Fail("not_editable");
    return;
  }
  // Text beside a secret could be compared with it, one letter at a time.
  if (IsPasswordField(target_)) {
    for (const WebElement& other : Inputs(target_.GetDocument())) {
      if (other != target_ && HoldsSecret(other)) {
        Fail("secret_in_form");
        return;
      }
    }
  }
  text_ = base::UTF8ToUTF16(action_->value);
  const bool multiline =
      !IsControl(target_) || IsInput(target_, FormControlType::kTextArea);
  base::ReplaceSubstringsAfterOffset(&text_, 0, u"\r\n", u"\n");
  base::ReplaceChars(text_, u"\r", u"\n", &text_);
  if (!multiline) {
    base::RemoveChars(text_, u"\n", &text_);
  }

  if (set) {
    result_->input_sent = true;
    base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
    target_.To<blink::WebFormControlElement>().SetValue(
        blink::WebString::FromUtf16(text_), /*send_events=*/true);
    if (alive) {
      FinishFill();
    }
    return;
  }

  std::string ignored;
  std::optional<gfx::PointF> point = ClickPoint(&ignored);
  if (point && IsHit(*point)) {
    Click(base::BindOnce(
        [](base::WeakPtr<AgentActions> self) {
          if (self) {
            self->Later(kPressDelay * 2,
                        base::BindOnce(&AgentActions::TypeFocused, self));
          }
        },
        action_factory_.GetWeakPtr()));
    return;
  }
  // A field under something else, a floating label for one.
  result_->input_sent = true;
  base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
  target_.Focus();
  if (alive) {
    TypeFocused();
  }
}

bool AgentActions::TargetHasFocus() const {
  // The element itself, also inside a shadow tree: not as a script sees it.
  WebElement focused = target_.GetDocument().FocusedElement();
  if (focused.IsNull()) {
    return false;
  }
  // A form control takes keys only when it is the one in focus. Keys sent to
  // what is around it would be the page's shortcuts.
  if (IsControl(target_)) {
    return focused == target_;
  }
  if (target_.ContainsViaFlatTree(&focused)) {
    return true;
  }
  // An editor's focus is on the editing host around the part named.
  WebElement host = target_;
  for (blink::WebNode node = target_.ParentNode(); !node.IsNull();
       node = node.ParentNode()) {
    WebElement element = node.DynamicTo<WebElement>();
    if (element.IsNull() || !element.IsContentEditable()) {
      break;
    }
    host = element;
  }
  return host.IsContentEditable() && focused == host;
}

bool AgentActions::FollowReplacedField() {
  if (target_.IsConnected() || !IsControl(target_) ||
      IsPasswordField(target_) ||
      secret_nodes_.contains(target_.GetDomNodeId())) {
    return false;
  }
  WebElement field =
      render_frame()->GetWebFrame()->GetDocument().FocusedElement();
  // The same field to the page: of the same type and name, and with the text
  // that was typed so far.
  if (field.IsNull() || !IsControl(field) ||
      ControlType(field) != ControlType(target_) || IsPasswordField(field) ||
      HoldsSecret(field) || IsDisabled(field) ||
      field.To<blink::WebFormControlElement>().IsReadOnly() ||
      field.GetAttribute("name") != target_.GetAttribute("name") ||
      (typed_ > 0 && FieldText(field) != text_.substr(0, typed_))) {
    return false;
  }
  target_ = field;
  if (typed_ > 0) {
    // A text the page copied over leaves the caret before it.
    target_.To<blink::WebFormControlElement>().SetSelectionRange(typed_,
                                                                 typed_);
  }
  return true;
}

bool AgentActions::ReadyForKeys(void (AgentActions::*step)(), bool* waits) {
  *waits = false;
  if (TargetHasFocus() || FollowReplacedField()) {
    return true;
  }
  if (!target_.IsConnected() && IsControl(target_) &&
      waits_for_field_ < kMaxReplacementWaits) {
    ++waits_for_field_;
    *waits = true;
    Later(kReplacementDelay,
          base::BindOnce(step, action_factory_.GetWeakPtr()));
  }
  return false;
}

void AgentActions::TypeFocused() {
  bool waits = false;
  if (!ReadyForKeys(&AgentActions::TypeFocused, &waits)) {
    if (!waits) {
      Fail("focus_moved");
    }
    return;
  }
  blink::WebLocalFrame* frame = render_frame()->GetWebFrame();
  // What was there is replaced. A password field is emptied first whatever it
  // held, so that nothing can be appended to it.
  base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
  if (IsPasswordField(target_) || HoldsSecret(target_)) {
    filled_values_.erase(target_.GetDomNodeId());
    agent_values_[target_.GetDomNodeId()] = text_;
    result_->input_sent = true;
    target_.To<blink::WebFormControlElement>().SetValue(blink::WebString(),
                                                        /*send_events=*/true);
    if (!alive) {
      return;
    }
    // Its handler may have sent the focus elsewhere.
    if (!TargetHasFocus()) {
      Fail("focus_moved");
      return;
    }
  }
  result_->input_sent = true;
  frame->ExecuteCommand(blink::WebString::FromAscii("SelectAll"));
  if (!alive) {
    return;
  }
  if (text_.empty()) {
    frame->ExecuteCommand(blink::WebString::FromAscii("Delete"));
    if (alive) {
      FinishFill();
    }
    return;
  }
  if (text_.size() > kMaxKeyedCharacters) {
    frame->ExecuteCommand(blink::WebString::FromAscii("InsertText"),
                          blink::WebString::FromUtf16(text_));
    if (alive) {
      FinishFill();
    }
    return;
  }
  TypeNext();
}

void AgentActions::TypeNext() {
  if (typed_ >= text_.size()) {
    FinishFill();
    return;
  }
  bool waits = false;
  if (!ReadyForKeys(&AgentActions::TypeNext, &waits)) {
    if (!waits) {
      result_->typed = typed_;
      result_->total = text_.size();
      Fail("focus_moved");
    }
    return;
  }
  base::i18n::UTF16CharIterator iterator(
      std::u16string_view(text_).substr(typed_));
  const base_icu::UChar32 character = iterator.get();
  iterator.Advance();
  const std::u16string one = text_.substr(typed_, iterator.array_pos());
  typed_ += iterator.array_pos();

  base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
  if (character == '\n') {
    // A line break never presses Enter.
    render_frame()->GetWebFrame()->ExecuteCommand(
        blink::WebString::FromAscii("InsertText"),
        blink::WebString::FromAscii("\n"));
  } else {
    int windows_key_code = 0;
    if (base::IsAsciiAlphaNumeric(character)) {
      windows_key_code = base::ToUpperASCII(static_cast<char>(character));
    } else if (character == ' ') {
      windows_key_code = ui::VKEY_SPACE;
    }
    SendKey(one, windows_key_code, std::string(), /*shift=*/false, one);
  }
  if (alive) {
    Later(kKeyDelay, base::BindOnce(&AgentActions::TypeNext, alive));
  }
}

void AgentActions::FinishFill() {
  // Replaced by its last key.
  bool waits = false;
  if (!target_.IsConnected() &&
      !ReadyForKeys(&AgentActions::FinishFill, &waits) && waits) {
    return;
  }
  const std::u16string value = FieldText(target_);
  const bool password = IsPasswordField(target_);
  agent_values_[target_.GetDomNodeId()] = value;
  std::u16string wanted = text_;
  std::u16string actual = value;
  if (!IsControl(target_)) {
    // Editors keep spaces and line breaks in their own ways.
    base::ReplaceChars(actual, u"\u00a0", u" ", &actual);
    base::RemoveChars(actual, u"\n\u200b", &actual);
    base::RemoveChars(wanted, u"\n\u200b", &wanted);
  }
  result_->verified = actual == wanted;
  result_->length = value.size();
  if (!password) {
    result_->actual = base::UTF16ToUTF8(value);
  }
  if (result_->verified && action_->leave_field) {
    base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
    target_.Blur();
    if (!alive) {
      return;
    }
  }
  Finish();
}

void AgentActions::Select() {
  blink::WebSelectElement select =
      target_.DynamicTo<blink::WebSelectElement>();
  if (select.IsNull()) {
    Fail(target_.IsNull() ? "not_found" : "not_select");
    return;
  }
  if (IsDisabled(target_)) {
    Fail("disabled");
    return;
  }
  int index = 0;
  for (const WebElement& item : select.GetListItems()) {
    blink::WebOptionElement option = item.DynamicTo<blink::WebOptionElement>();
    if (option.IsNull()) {
      continue;
    }
    bool wanted = false;
    if (action_->option_value) {
      wanted = option.Value().Utf8() == *action_->option_value;
    } else if (action_->option_label) {
      wanted =
          base::CollapseWhitespaceASCII(option.Label().Utf8(), false) ==
          base::CollapseWhitespaceASCII(*action_->option_label, false);
    } else {
      wanted = index == action_->option_index;
    }
    ++index;
    if (!wanted) {
      continue;
    }
    if (!option.IsEnabled()) {
      Fail("option_disabled");
      return;
    }
    result_->input_sent = true;
    result_->verified = true;
    base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
    select.SelectOption(&option, /*send_events=*/true);
    if (alive) {
      Finish();
    }
    return;
  }
  Fail("option_not_found");
}

void AgentActions::SendKey(const std::u16string& key,
                           int windows_key_code,
                           const std::string& code,
                           bool shift,
                           const std::u16string& text) {
  base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
  const int modifiers =
      shift ? WebInputEvent::kShiftKey : WebInputEvent::kNoModifiers;
  for (WebInputEvent::Type type :
       {WebInputEvent::Type::kRawKeyDown, WebInputEvent::Type::kChar,
        WebInputEvent::Type::kKeyUp}) {
    if (type == WebInputEvent::Type::kChar && text.empty()) {
      continue;
    }
    blink::WebFrameWidget* widget = Widget();
    if (!widget) {
      return;
    }
    blink::WebKeyboardEvent event(type, modifiers, ui::EventTimeForNow());
    event.windows_key_code = windows_key_code;
    event.native_key_code = 0;
    if (!code.empty()) {
      event.dom_code =
          static_cast<int>(ui::KeycodeConverter::CodeStringToDomCode(code));
    }
    event.dom_key = key.size() == 1
                        ? ui::DomKey::FromCharacter(key[0])
                        : ui::KeycodeConverter::KeyStringToDomKey(
                              base::UTF16ToUTF8(key));
    for (size_t i = 0; i < text.size() && i + 1 < event.text.size(); ++i) {
      event.text[i] = text[i];
      event.unmodified_text[i] = text[i];
    }
    result_->input_sent = true;
    widget->HandleInputEvent(
        blink::WebCoalescedInputEvent(event, ui::LatencyInfo()));
    // The page may have cancelled the action, or be gone.
    if (!alive) {
      return;
    }
  }
}

void AgentActions::PressKey() {
  const Key* key = nullptr;
  for (const Key& candidate : kKeys) {
    if (action_->value == candidate.name) {
      key = &candidate;
    }
  }
  if (!key) {
    Fail("not_found");
    return;
  }
  const bool shift = action_->value == "Shift+Tab";
  WebElement focused =
      render_frame()->GetWebFrame()->GetDocument().FocusedElement();
  // Anything that would change a password the person typed empties it first.
  const std::string& name = action_->value;
  if (name != "Tab" && name != "Shift+Tab" && name != "Enter" &&
      name != "Escape" && !focused.IsNull()) {
    NoteSecret(focused, /*tell_browser=*/false);
    if (HoldsSecret(focused)) {
      filled_values_.erase(focused.GetDomNodeId());
      result_->input_sent = true;
      base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
      focused.To<blink::WebFormControlElement>().SetValue(
          blink::WebString(), /*send_events=*/true);
      if (!alive) {
        return;
      }
    }
  }
  base::WeakPtr<AgentActions> alive = action_factory_.GetWeakPtr();
  SendKey(base::UTF8ToUTF16(key->key), key->windows_key_code, key->code, shift,
          base::UTF8ToUTF16(key->text));
  if (alive) {
    Finish();
  }
}

void AgentActions::Scroll() {
  WebElement box;
  const bool horizontal = action_->value == "left" || action_->value == "right";
  const float sign =
      action_->value == "up" || action_->value == "left" ? -1.f : 1.f;
  blink::WebDocument document = render_frame()->GetWebFrame()->GetDocument();
  // The box asked for, or the nearest one around it that scrolls.
  for (blink::WebNode node = target_; !node.IsNull(); node = node.ParentNode()) {
    WebElement element = node.DynamicTo<WebElement>();
    if (!element.IsNull() && element != document.DocumentElement() &&
        !element.HasHTMLTagName("body") &&
        (horizontal ? element.IsUserScrollableX()
                    : element.IsUserScrollableY())) {
      box = element;
      break;
    }
  }
  gfx::Size visible;
  if (box.IsNull()) {
    box = document.ScrollingElement();
    if (Widget()) {
      visible = Widget()->VisibleViewportSize();
    }
  } else {
    visible = box.VisibleBoundsInWidget().size();
    if (visible.IsEmpty()) {
      visible = box.BoundsInWidget().size();
    }
  }
  if (box.IsNull()) {
    Finish();
    return;
  }
  const gfx::Vector2dF before = box.GetScrollOffset();
  gfx::Vector2dF after = before;
  if (horizontal) {
    after.set_x(before.x() + sign * visible.width() * kScrollFraction);
  } else {
    after.set_y(before.y() + sign * visible.height() * kScrollFraction);
  }
  result_->input_sent = true;
  box.SetScrollOffset(after);
  result_->scrolled = box.GetScrollOffset() != before;
  Finish();
}

}  // namespace cloud_chrome
