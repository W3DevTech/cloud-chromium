// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_protocol.h"

#include <algorithm>
#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "base/i18n/case_conversion.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "crypto/sha2.h"

namespace cloud_chrome::local_agent {

namespace {

constexpr size_t kMaxIdBytes = 256;
constexpr size_t kMaxRequestIdBytes = 128;
constexpr size_t kMaxClientNameCharacters = 80;
constexpr size_t kProfileIdBytes = 4;

HttpError Invalid(std::string message) {
  return {
      .status = 400, .code = "INVALID_ARGUMENT", .message = std::move(message)};
}

std::optional<base::DictValue> ReadBody(std::string_view body) {
  return base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC);
}

std::optional<uint64_t> ReadUnsigned(const base::DictValue& dict,
                                     std::string_view key) {
  const std::optional<double> number = dict.FindDouble(key);
  if (!number || !std::isfinite(*number) || *number < 0 ||
      std::trunc(*number) != *number || *number > 9007199254740991.0) {
    return std::nullopt;
  }
  return static_cast<uint64_t>(*number);
}

// A required, non-empty string.
bool ReadString(const base::DictValue& dict,
                std::string_view key,
                size_t max_bytes,
                std::string* out) {
  const std::string* value = dict.FindString(key);
  if (!value || value->empty() || value->size() > max_bytes) {
    return false;
  }
  *out = *value;
  return true;
}

// An optional string: false only when it is there and is not usable.
bool ReadOptionalString(const base::DictValue& dict,
                        std::string_view key,
                        std::string* out) {
  return !dict.Find(key) || ReadString(dict, key, kMaxIdBytes, out);
}

size_t CountCharacters(std::string_view utf8) {
  return std::count_if(utf8.begin(), utf8.end(), [](char c) {
    return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
  });
}

std::string CutText(const std::string* text) {
  if (!text) {
    return std::string();
  }
  std::string cut;
  base::TruncateUTF8ToByteSize(*text, kMaxNodeTextBytes, &cut);
  return cut;
}

}  // namespace

std::string ToJson(const base::DictValue& value) {
  return base::WriteJson(value).value_or("{}");
}

std::string ErrorBody(std::string_view code, std::string_view message) {
  return ToJson(base::DictValue().Set(
      "error", base::DictValue().Set("code", code).Set("message", message)));
}

std::string ErrorBody(const HttpError& error) {
  return ErrorBody(error.code, error.message);
}

base::expected<SessionRequest, HttpError> ParseSessionRequest(
    std::string_view body) {
  const std::optional<base::DictValue> dict = ReadBody(body);
  if (!dict) {
    return base::unexpected(Invalid("The body must be a JSON object."));
  }
  const std::optional<uint64_t> version =
      ReadUnsigned(*dict, "protocolVersion");
  if (!version) {
    return base::unexpected(Invalid("protocolVersion is missing."));
  }
  if (*version != kProtocolVersion) {
    return base::unexpected(HttpError{426, "UNSUPPORTED_PROTOCOL",
                                      base::StrCat(
                                          {"This browser speaks version ",
                                           base::NumberToString(
                                               kProtocolVersion),
                                           "."})});
  }
  SessionRequest request;
  const std::optional<uint64_t> pid = ReadUnsigned(*dict, "clientPid");
  if (!ReadString(*dict, "clientName", kMaxClientNameCharacters * 4,
                  &request.client_name) ||
      CountCharacters(request.client_name) > kMaxClientNameCharacters || !pid ||
      *pid > 0x7fffffff) {
    return base::unexpected(
        Invalid("clientName (1 to 80 characters) and clientPid are needed."));
  }
  request.client_pid = static_cast<int>(*pid);
  if (const base::Value* id = dict->Find("programId")) {
    const std::string* text = id->GetIfString();
    if (!text || text->size() != 32 ||
        !std::ranges::all_of(*text, [](char c) {
          return base::IsAsciiDigit(c) || (c >= 'a' && c <= 'f');
        })) {
      return base::unexpected(
          Invalid("programId is 32 lower-case hex characters."));
    }
    request.program_id = *text;
  }
  return request;
}

base::expected<TaskName, HttpError> ParseName(std::string_view utf8) {
  const HttpError invalid{.status = 400,
                          .code = "INVALID_NAME",
                          .message = "Give the task a name of 1 to 80 "
                                     "characters."};
  if (CountCharacters(utf8) > kMaxNameCharacters) {
    return base::unexpected(invalid);
  }
  TaskName name;
  name.shown = agent_control::SanitizeDisplayText(utf8, kMaxNameCharacters);
  if (name.shown.empty()) {
    return base::unexpected(invalid);
  }
  name.key = base::i18n::FoldCase(name.shown);
  return name;
}

CreateRequest::CreateRequest() = default;
CreateRequest::CreateRequest(const CreateRequest&) = default;
CreateRequest& CreateRequest::operator=(const CreateRequest&) = default;
CreateRequest::~CreateRequest() = default;

base::expected<CreateRequest, HttpError> ParseCreateRequest(
    std::string_view body) {
  const std::optional<base::DictValue> dict = ReadBody(body);
  if (!dict) {
    return base::unexpected(Invalid("The body must be a JSON object."));
  }
  CreateRequest request;
  const std::string* name = nullptr;
  for (const auto [key, value] : *dict) {
    if (key == "name" && value.is_string()) {
      name = &value.GetString();
    } else if (key == "profile" && value.is_string()) {
      request.profile = value.GetString();
    } else if (key == "emptyProfile" && value.is_bool() && value.GetBool()) {
      request.empty_profile = true;
    } else {
      return base::unexpected(Invalid(
          "The body takes name, and either profile or \"emptyProfile\": "
          "true."));
    }
  }
  if (request.profile && request.empty_profile) {
    return base::unexpected(
        Invalid("Give profile or emptyProfile, not both."));
  }
  auto parsed = ParseName(name ? std::string_view(*name) : std::string_view());
  if (!parsed.has_value()) {
    return base::unexpected(parsed.error());
  }
  request.name = *std::move(parsed);
  return request;
}

std::string ProfileId(std::string_view user_data_dir,
                      std::string_view base_name) {
  const std::string hash = crypto::SHA256HashString(
      base::StrCat({user_data_dir, "\n", base_name}));
  return "p-" + base::HexEncodeLower(
                    base::as_byte_span(hash).first(kProfileIdBytes));
}

Command::Command() = default;
Command::Command(Command&&) = default;
Command& Command::operator=(Command&&) = default;
Command::~Command() = default;

base::expected<Command, HttpError> ParseCommand(std::string_view body) {
  std::optional<base::DictValue> dict = ReadBody(body);
  if (!dict) {
    return base::unexpected(Invalid("The body must be a JSON object."));
  }
  Command command;
  std::string version;
  const std::optional<uint64_t> epoch = ReadUnsigned(*dict, "expectedEpoch");
  const std::optional<uint64_t> generation =
      ReadUnsigned(*dict, "expectedRuntimeGeneration");
  const std::optional<uint64_t> deadline = ReadUnsigned(*dict, "deadlineMs");
  const base::DictValue* params = dict->FindDict("params");
  if (!ReadString(*dict, "protocolVersion", 8, &version) || version != "v1" ||
      !ReadString(*dict, "requestId", kMaxRequestIdBytes,
                  &command.request_id) ||
      !ReadString(*dict, "spaceId", kMaxIdBytes, &command.space_id) ||
      !ReadString(*dict, "method", kMaxIdBytes, &command.method) ||
      !ReadOptionalString(*dict, "taskId", &command.task_id) ||
      !ReadOptionalString(*dict, "pageId", &command.page_id) || !epoch ||
      !generation || !deadline || !params ||
      (dict->Find("expectedDocumentGeneration") &&
       !ReadUnsigned(*dict, "expectedDocumentGeneration"))) {
    return base::unexpected(Invalid("The command envelope is not valid."));
  }
  command.expected_epoch = *epoch;
  command.expected_runtime_generation = *generation;
  command.deadline_ms = *deadline;
  command.params = params->Clone();
  command.envelope = std::move(*dict);
  return command;
}

base::DictValue AppliedReceipt(std::string_view request_id,
                               base::DictValue result) {
  return base::DictValue()
      .Set("requestId", request_id)
      .Set("status", "applied")
      .Set("runtimeGeneration", 1)
      .Set("result", std::move(result));
}

base::DictValue FailedReceipt(std::string_view request_id,
                              std::string_view code) {
  return base::DictValue()
      .Set("requestId", request_id)
      .Set("status", code == "OUTCOME_UNKNOWN" ? "unknown" : "failed")
      .Set("errorCode", code)
      .Set("runtimeGeneration", 1);
}

base::DictValue RefusalReceipt(std::string_view request_id,
                               Refusal refusal,
                               uint64_t current_epoch) {
  const bool person = refusal == Refusal::kPersonInControl;
  base::DictValue detail;
  detail.Set("reason", person ? "person_in_control" : "snapshot_required");
  detail.Set("message",
             person ? "The person is in control of this browser. Agent actions "
                      "are not accepted until they hand control back."
                    : "The person changed the page and handed control back. "
                      "Take a new snapshot before acting.");
  detail.Set("retryable", !person);
  detail.Set("nextStep",
             person ? "Wait for the person to hand control back, then take a "
                      "new snapshot."
                    : "Send page.snapshot with the current lease epoch.");
  detail.Set("currentEpoch", static_cast<int>(current_epoch));
  base::DictValue receipt = FailedReceipt(request_id, "LEASE_STALE");
  receipt.Set("refusal", std::move(detail));
  return receipt;
}

Admission Admit(std::string_view method,
                agent_control::Phase phase,
                uint64_t expected_epoch,
                uint64_t epoch) {
  const bool ends_or_reads_task =
      method == "task.get" || method == "task.list" ||
      method == "task.finish" || method == "task.cancel";
  // Naming the work touches no page: a returning agent may do it while the
  // person has the Space and right after they hand it back.
  if (method == "task.create" && phase != agent_control::Phase::kAgent) {
    return Admission::kAllow;
  }
  if (phase == agent_control::Phase::kPerson) {
    // These stay usable whatever epoch the agent last saw.
    return ends_or_reads_task ? Admission::kAllow : Admission::kPersonInControl;
  }
  if (phase == agent_control::Phase::kHandedBack) {
    // Asking the person to take over again is always allowed, as the control
    // plane allows it.
    // So is answering a dialog: a page that waits cannot be looked at, so
    // the look could never come first.
    if (!ends_or_reads_task && method != "task.interrupt" &&
        method != "pages.list" && method != "page.snapshot" &&
        method != "page.dialog") {
      return Admission::kSnapshotRequired;
    }
    // A look with the old epoch is told the new one.
    if (method == "page.snapshot" && expected_epoch != epoch) {
      return Admission::kSnapshotRequired;
    }
  }
  return expected_epoch == epoch ? Admission::kAllow : Admission::kStaleEpoch;
}

base::ListValue NodesInReadingOrder(const base::DictValue& snapshot) {
  base::ListValue out;
  const base::ListValue* nodes = snapshot.FindList("nodes");
  if (!nodes) {
    return out;
  }
  std::map<int, const base::DictValue*> by_id;
  for (const base::Value& value : *nodes) {
    const base::DictValue* node = value.GetIfDict();
    const std::optional<int> id =
        node ? node->FindIntByDottedPath("ref.nodeId") : std::nullopt;
    if (id) {
      by_id.emplace(*id, node);
    }
  }
  std::vector<std::pair<int, int>> stack;  // Node id and depth.
  std::set<int> seen;
  if (const std::optional<int> root = snapshot.FindInt("rootId")) {
    stack.emplace_back(*root, 0);
  }
  while (!stack.empty()) {
    const auto [id, depth] = stack.back();
    stack.pop_back();
    const auto it = by_id.find(id);
    if (it == by_id.end() || !seen.insert(id).second) {
      continue;
    }
    const base::DictValue& node = *it->second;
    const std::string* role = node.FindString("role");
    base::DictValue item;
    item.Set("role", role ? *role : std::string());
    item.Set("name", CutText(node.FindString("name")));
    const std::string value = CutText(node.FindString("value"));
    if (!value.empty()) {
      item.Set("value", value);
    }
    item.Set("depth", depth);
    if (const std::string* ref = node.FindString("agentRef")) {
      item.Set("ref", *ref);
    }
    for (const char* state : {"checked", "selected", "disabled", "readonly",
                              "expanded", "required", "invalid", "href"}) {
      if (const base::Value* set = node.Find(state)) {
        item.Set(state, set->Clone());
      }
    }
    out.Append(std::move(item));
    if (const base::ListValue* children = node.FindList("childIds")) {
      for (size_t i = children->size(); i > 0; --i) {
        if (const std::optional<int> child = (*children)[i - 1].GetIfInt()) {
          stack.emplace_back(*child, depth + 1);
        }
      }
    }
  }
  return out;
}

ActionRequest::ActionRequest() = default;
ActionRequest::ActionRequest(ActionRequest&&) = default;
ActionRequest& ActionRequest::operator=(ActionRequest&&) = default;
ActionRequest::~ActionRequest() = default;

bool IsActionMethod(std::string_view method) {
  return method == "page.element_click" || method == "page.element_fill" ||
         method == "page.element_select" || method == "page.element_press" ||
         method == "page.scroll";
}

std::optional<ActionRequest> ParseAction(const Command& command) {
  // Bytes. A request body is at most 64 KiB, whatever it holds.
  constexpr size_t kMaxValue = 50000;
  constexpr size_t kMaxOption = 1024;
  constexpr size_t kMaxRef = 64;
  static constexpr std::string_view kKeys[] = {
      "Tab",        "Shift+Tab", "Enter",     "Space",     "Escape",
      "Backspace",  "Delete",    "ArrowUp",   "ArrowDown", "ArrowLeft",
      "ArrowRight", "Home",      "End",       "PageUp",    "PageDown"};
  ActionRequest request;
  request.action = mojom::AgentAction::New();
  mojom::AgentAction& action = *request.action;
  const std::optional<double> generation =
      command.envelope.FindDouble("expectedDocumentGeneration");
  if (!generation || *generation < 0) {
    return std::nullopt;
  }
  request.document_generation = static_cast<uint64_t>(*generation);
  const base::DictValue& params = command.params;
  if (const base::Value* target = params.Find("target")) {
    const std::string* ref =
        target->is_dict() ? target->GetDict().FindString("ref") : nullptr;
    if (!ref || ref->empty() || ref->size() > kMaxRef) {
      return std::nullopt;
    }
    request.ref = *ref;
  }
  if (command.method == "page.element_click") {
    action.kind = mojom::AgentActionKind::kClick;
  } else if (command.method == "page.element_fill") {
    action.kind = mojom::AgentActionKind::kFill;
    const std::string* value = params.FindString("value");
    if (!value || value->size() > kMaxValue) {
      return std::nullopt;
    }
    action.value = *value;
    action.leave_field = params.FindBool("leaveField").value_or(true);
  } else if (command.method == "page.element_select") {
    action.kind = mojom::AgentActionKind::kSelect;
    const std::string* value = params.FindString("value");
    const std::string* label = params.FindString("label");
    const std::optional<int> index = params.FindInt("index");
    if ((value != nullptr) + (label != nullptr) + index.has_value() != 1 ||
        (value && value->size() > kMaxOption) ||
        (label && label->size() > kMaxOption) || (index && *index < 0)) {
      return std::nullopt;
    }
    if (value) {
      action.option_value = *value;
    } else if (label) {
      action.option_label = *label;
    } else {
      action.option_index = *index;
    }
  } else if (command.method == "page.element_press") {
    action.kind = mojom::AgentActionKind::kPress;
    const std::string* key = params.FindString("key");
    if (!key || !std::ranges::contains(kKeys, *key)) {
      return std::nullopt;
    }
    action.value = *key;
    return request.ref.empty() ? std::optional(std::move(request))
                               : std::nullopt;
  } else if (command.method == "page.scroll") {
    action.kind = mojom::AgentActionKind::kScroll;
    const std::string* direction = params.FindString("direction");
    if (!direction || (*direction != "up" && *direction != "down" &&
                       *direction != "left" && *direction != "right")) {
      return std::nullopt;
    }
    action.value = *direction;
    return request;
  } else {
    return std::nullopt;
  }
  if (request.ref.empty()) {
    return std::nullopt;
  }
  return request;
}

DialogAnswer::DialogAnswer() = default;
DialogAnswer::DialogAnswer(const DialogAnswer&) = default;
DialogAnswer::~DialogAnswer() = default;

std::optional<DialogAnswer> ParseDialogAnswer(const Command& command) {
  constexpr size_t kMaxId = 64;
  constexpr size_t kMaxText = 50000;
  const std::string* id = command.params.FindString("dialogId");
  const std::string* action = command.params.FindString("action");
  const base::Value* text = command.params.Find("text");
  if (!command.envelope.FindDouble("expectedDocumentGeneration") || !id ||
      id->empty() || id->size() > kMaxId || !action ||
      (*action != "accept" && *action != "dismiss") ||
      (text && (!text->is_string() || text->GetString().size() > kMaxText))) {
    return std::nullopt;
  }
  DialogAnswer answer;
  answer.dialog_id = *id;
  answer.accept = *action == "accept";
  if (text) {
    answer.text = text->GetString();
  }
  return answer;
}

SecretRequest::SecretRequest() = default;
SecretRequest::SecretRequest(const SecretRequest&) = default;
SecretRequest::SecretRequest(SecretRequest&&) = default;
SecretRequest& SecretRequest::operator=(const SecretRequest&) = default;
SecretRequest& SecretRequest::operator=(SecretRequest&&) = default;
SecretRequest::~SecretRequest() = default;

bool IsSecretMethod(std::string_view method) {
  return method == "login.fill" || method == "secret.ask" ||
         method == "secret.fill";
}

namespace {

constexpr size_t kMaxRefBytes = 64;
constexpr size_t kMaxUsernameBytes = 256;
constexpr size_t kMaxSecretFields = 8;
constexpr size_t kMaxPasswordFields = 3;

// An optional string of at most `max` bytes, without it empty. False when it
// is there and is not usable.
bool Optional(const base::DictValue& params,
              std::string_view key,
              size_t max,
              std::string* out) {
  return !params.Find(key) || ReadString(params, key, max, out);
}

// The `fields` of secret.ask and secret.fill.
bool ReadFields(const base::DictValue& params,
                std::vector<SecretField>* out) {
  const base::ListValue* fields = params.FindList("fields");
  if (!fields || fields->empty() || fields->size() > kMaxSecretFields) {
    return false;
  }
  for (const base::Value& value : *fields) {
    const base::DictValue* dict = value.GetIfDict();
    const std::string* kind = dict ? dict->FindString("kind") : nullptr;
    SecretField field;
    if (!kind || !ReadString(*dict, "ref", kMaxRefBytes, &field.ref)) {
      return false;
    }
    if (*kind == "username") {
      field.kind = mojom::AgentSecretKind::kUsername;
    } else if (*kind == "password") {
      field.kind = mojom::AgentSecretKind::kPassword;
    } else if (*kind == "code") {
      field.kind = mojom::AgentSecretKind::kCode;
    } else {
      return false;
    }
    out->push_back(std::move(field));
  }
  return true;
}

}  // namespace

std::optional<SecretRequest> ParseSecretRequest(const Command& command) {
  SecretRequest request;
  const std::optional<double> generation =
      command.envelope.FindDouble("expectedDocumentGeneration");
  if (!generation || *generation < 0) {
    return std::nullopt;
  }
  request.document_generation = static_cast<uint64_t>(*generation);
  const base::DictValue& params = command.params;
  if (!Optional(params, "reason", kMaxReasonBytes, &request.reason) &&
      !(params.FindString("reason") && params.FindString("reason")->empty())) {
    return std::nullopt;
  }
  auto count = [&](mojom::AgentSecretKind kind) {
    return static_cast<size_t>(
        std::ranges::count(request.fields, kind, &SecretField::kind));
  };
  if (command.method == "login.fill") {
    std::string username;
    std::string password;
    if (!Optional(params, "usernameRef", kMaxRefBytes, &username) ||
        !Optional(params, "passwordRef", kMaxRefBytes, &password) ||
        !Optional(params, "accountId", kMaxRefBytes, &request.account_id) ||
        !Optional(params, "username", kMaxUsernameBytes, &request.username) ||
        (username.empty() && password.empty())) {
      return std::nullopt;
    }
    if (!username.empty()) {
      request.fields.push_back({username, mojom::AgentSecretKind::kUsername});
    }
    if (!password.empty()) {
      request.fields.push_back({password, mojom::AgentSecretKind::kPassword});
    }
  } else if (command.method == "secret.ask") {
    const std::string* kind = params.FindString("kind");
    if (!kind || !ReadFields(params, &request.fields) ||
        !Optional(params, "replaces", kMaxRefBytes, &request.replaces)) {
      return std::nullopt;
    }
    const size_t usernames = count(mojom::AgentSecretKind::kUsername);
    const size_t passwords = count(mojom::AgentSecretKind::kPassword);
    const size_t codes = count(mojom::AgentSecretKind::kCode);
    if (*kind == "login" && !codes && usernames <= 1 && passwords <= 1) {
      request.ask = SecretRequest::Ask::kLogin;
    } else if (*kind == "password" && !codes && !usernames &&
               passwords <= kMaxPasswordFields) {
      request.ask = SecretRequest::Ask::kPassword;
    } else if (*kind == "code" && !usernames && !passwords) {
      request.ask = SecretRequest::Ask::kCode;
    } else {
      return std::nullopt;
    }
    if (const base::Value* problem = params.Find("problem")) {
      if (!problem->is_string() || problem->GetString() != "refused") {
        return std::nullopt;
      }
      request.refused = true;
    }
  } else if (command.method == "secret.fill") {
    if (!ReadString(params, "secretRef", kMaxRefBytes, &request.secret_ref) ||
        !ReadFields(params, &request.fields)) {
      return std::nullopt;
    }
  } else {
    return std::nullopt;
  }
  return request;
}

std::optional<SecretStatusRequest> ParseSecretStatus(const Command& command) {
  SecretStatusRequest request;
  if (!ReadString(command.params, "askId", kMaxRefBytes, &request.ask_id)) {
    return std::nullopt;
  }
  if (command.params.Find("waitMs")) {
    const std::optional<uint64_t> wait =
        ReadUnsigned(command.params, "waitMs");
    if (!wait || *wait > static_cast<uint64_t>(
                             kMaxSecretWait.InMilliseconds())) {
      return std::nullopt;
    }
    request.wait = base::Milliseconds(*wait);
  }
  request.withdraw = command.params.FindBool("withdraw").value_or(false);
  return request;
}

base::DictValue BrowserRefusalReceipt(std::string_view request_id,
                                      std::string_view reason) {
  base::DictValue receipt = FailedReceipt(request_id, "INVALID_ARGUMENT");
  receipt.Set("failure", base::DictValue().Set("reason", reason));
  return receipt;
}

ReceiptCache::ReceiptCache() = default;
ReceiptCache::~ReceiptCache() = default;

ReceiptCache::Entry* ReceiptCache::Find(std::string_view request_id) {
  for (Entry& entry : entries_) {
    if (entry.request_id == request_id) {
      return &entry;
    }
  }
  return nullptr;
}

void ReceiptCache::Add(std::string request_id, std::string body) {
  entries_.push_back({std::move(request_id), std::move(body), std::string()});
  if (entries_.size() > kSize) {
    entries_.pop_front();
  }
}

void ReceiptCache::Finish(std::string_view request_id, std::string receipt) {
  if (Entry* entry = Find(request_id)) {
    entry->receipt = std::move(receipt);
  }
}

void ReceiptCache::Remove(std::string_view request_id) {
  std::erase_if(entries_, [&](const Entry& entry) {
    return entry.request_id == request_id;
  });
}

}  // namespace cloud_chrome::local_agent
