// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_PROTOCOL_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_PROTOCOL_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>

#include "base/time/time.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "chrome/common/cloud_chrome/agent_actions.mojom.h"
#include "chrome/browser/cloud_chrome/agent_control/control_view.h"

// The wire protocol, version 2: what can be decided from the bytes alone.
namespace cloud_chrome::local_agent {

inline constexpr int kProtocolVersion = 3;
inline constexpr size_t kMaxNameCharacters = 80;
// The reason an agent gives with task.interrupt, as received and as shown.
inline constexpr size_t kMaxReasonBytes = 1000;
inline constexpr size_t kMaxReasonCharacters = 200;
inline constexpr base::TimeDelta kMaxCommandDuration = base::Seconds(120);
inline constexpr size_t kMaxSnapshotNodes = 2048;
inline constexpr size_t kMaxNodeTextBytes = 2000;

// An answer outside a command receipt.
struct HttpError {
  int status = 400;
  std::string code;
  std::string message;
};

std::string ToJson(const base::DictValue& value);
std::string ErrorBody(std::string_view code, std::string_view message);
std::string ErrorBody(const HttpError& error);

struct SessionRequest {
  std::string client_name;
  int client_pid = 0;
};
base::expected<SessionRequest, HttpError> ParseSessionRequest(
    std::string_view body);

// The name of a task, which is also the name of its Space.
struct TaskName {
  // As shown: cleaned of characters that could mislead.
  std::u16string shown;
  // Two names with the same key are the same name.
  std::u16string key;
};
// Fails with INVALID_NAME. Nothing is cut: two long names with the same start
// must not be one.
base::expected<TaskName, HttpError> ParseName(std::string_view utf8);

// The body of /product/spaces/create.
struct CreateRequest {
  CreateRequest();
  CreateRequest(const CreateRequest&);
  CreateRequest& operator=(const CreateRequest&);
  ~CreateRequest();

  TaskName name;
  // The id or the name of a profile of the person's.
  std::optional<std::string> profile;
  // A new empty profile, even when profiles are switched on.
  bool empty_profile = false;
};
base::expected<CreateRequest, HttpError> ParseCreateRequest(
    std::string_view body);

// The id of the profile in directory `base_name`: it survives a rename and
// shows no path.
std::string ProfileId(std::string_view user_data_dir,
                      std::string_view base_name);

struct Command {
  Command();
  Command(Command&&);
  Command& operator=(Command&&);
  ~Command();

  std::string request_id;
  std::string space_id;
  std::string task_id;
  std::string page_id;
  std::string method;
  uint64_t expected_epoch = 0;
  uint64_t expected_runtime_generation = 0;
  uint64_t deadline_ms = 0;
  base::DictValue params;
  // The whole envelope, as the page runtime takes it.
  base::DictValue envelope;
};
// An error means the body is not a command envelope.
base::expected<Command, HttpError> ParseCommand(std::string_view body);

base::DictValue AppliedReceipt(std::string_view request_id,
                               base::DictValue result);
// `code` is a contract error code; OUTCOME_UNKNOWN gives status "unknown".
base::DictValue FailedReceipt(std::string_view request_id,
                              std::string_view code);

enum class Refusal { kPersonInControl, kSnapshotRequired };
base::DictValue RefusalReceipt(std::string_view request_id,
                               Refusal refusal,
                               uint64_t current_epoch);

enum class Admission {
  kAllow,
  kPersonInControl,
  kSnapshotRequired,
  kStaleEpoch,
};
// Whether a command may run now; `phase` is kAgent, kPerson or kHandedBack.
Admission Admit(std::string_view method,
                agent_control::Phase phase,
                uint64_t expected_epoch,
                uint64_t epoch);

// The nodes of a page runtime snapshot (`rootId` and `nodes` with `childIds`)
// in reading order, each with its depth and with long texts cut.
base::ListValue NodesInReadingOrder(const base::DictValue& snapshot);

// What an action command asks for.
struct ActionRequest {
  ActionRequest();
  ActionRequest(ActionRequest&&);
  ActionRequest& operator=(ActionRequest&&);
  ~ActionRequest();

  mojom::AgentActionPtr action;
  // Empty: the focused element for a key, the page for a scroll.
  std::string ref;
  uint64_t document_generation = 0;
};
bool IsActionMethod(std::string_view method);
// Nullopt when the parameters are not those of the method.
std::optional<ActionRequest> ParseAction(const Command& command);

// An action or an address the browser does not allow, by the reason the agent
// is told.
base::DictValue BrowserRefusalReceipt(std::string_view request_id,
                                      std::string_view reason);

// The last answers by requestId, so that a repeated command runs once.
class ReceiptCache {
 public:
  static constexpr size_t kSize = 64;

  struct Entry {
    std::string request_id;
    std::string body;
    // Empty while the command runs.
    std::string receipt;
  };

  ReceiptCache();
  ~ReceiptCache();

  Entry* Find(std::string_view request_id);
  void Add(std::string request_id, std::string body);
  void Finish(std::string_view request_id, std::string receipt);
  // Forgets a command that was not run.
  void Remove(std::string_view request_id);

 private:
  std::deque<Entry> entries_;
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_PROTOCOL_H_
