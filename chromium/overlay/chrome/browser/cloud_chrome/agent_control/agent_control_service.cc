// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/agent_control_service.h"

#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/logging.h"
#include "base/uuid.h"
#include "build/build_config.h"
#include "chrome/browser/cloud_chrome/agent_control/agent_control_client.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_POSIX)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cloud_chrome::agent_control {

namespace {

constexpr char kTestConfigSwitch[] = "cloud-chrome-agent-control-test-config";
constexpr int64_t kMaxConfigBytes = 8 * 1024;

// The test configuration: {"origin","spaceId","bearer"}. It carries a bearer
// token, so the file must be private to the user (mode 0600, owned by the
// user), and the token is only ever sent to a loopback origin.
std::optional<AgentControlClient::Config> ReadTestConfig() {
  const base::CommandLine* command_line = base::CommandLine::ForCurrentProcess();
  if (!command_line->HasSwitch(kTestConfigSwitch)) {
    return std::nullopt;
  }
  const base::FilePath path =
      command_line->GetSwitchValuePath(kTestConfigSwitch);
  if (!path.IsAbsolute() || path.ReferencesParent()) {
    return std::nullopt;
  }
#if BUILDFLAG(IS_POSIX)
  struct stat info = {};
  if (lstat(path.value().c_str(), &info) != 0 || !S_ISREG(info.st_mode) ||
      info.st_uid != geteuid() || (info.st_mode & 0077) != 0 ||
      info.st_size <= 0 || info.st_size > kMaxConfigBytes) {
    return std::nullopt;
  }
#endif
  std::string text;
  if (!base::ReadFileToStringWithMaxSize(path, &text, kMaxConfigBytes)) {
    return std::nullopt;
  }
  const auto parsed = base::JSONReader::ReadDict(text, base::JSON_PARSE_RFC);
  if (!parsed) {
    return std::nullopt;
  }
  const std::string* origin = parsed->FindString("origin");
  const std::string* space_id = parsed->FindString("spaceId");
  const std::string* bearer = parsed->FindString("bearer");
  if (!origin || !space_id || !bearer || space_id->empty() || bearer->empty()) {
    return std::nullopt;
  }
  const GURL url(*origin);
  if (!url.is_valid() || !url.SchemeIs("http") || url.host() != "127.0.0.1" ||
      !url.has_port() || url.has_username() || url.has_password() ||
      url.path() != "/" || url.has_query() || url.has_ref()) {
    return std::nullopt;
  }
  AgentControlClient::Config config;
  config.origin = url.DeprecatedGetOriginAsURL();
  config.space_id = *space_id;
  config.bearer = *bearer;
  config.viewer_id = "window-" + base::Uuid::GenerateRandomV4().AsLowercaseString().substr(0, 8);
  return config;
}

}  // namespace

AgentControlService::AgentControlService() = default;
AgentControlService::~AgentControlService() = default;

void AgentControlService::SetFactoryProvider(FactoryProvider provider) {
  factory_provider_ = std::move(provider);
}

AgentControlSession* AgentControlService::StartWatching(
    AgentControlClient::Config config,
    scoped_refptr<network::SharedURLLoaderFactory> factory) {
  if (!factory && factory_provider_) {
    factory = factory_provider_.Run();
  }
  if (!factory || config.space_id.empty()) {
    return nullptr;
  }
  const std::string space_id = config.space_id;
  auto session = std::make_unique<AgentControlSession>(space_id);
  auto client = std::make_unique<AgentControlClient>(
      std::move(config), std::move(factory), session.get());
  AgentControlClient* raw_client = client.get();
  session->SetBackend(std::move(client));
  // A second start for the same Space replaces the credentials. The windows
  // that show the Space follow the new session.
  AgentControlSession* result = AdoptSession(std::move(session));
  raw_client->Start();
  return result;
}

AgentControlSession* AgentControlService::AdoptSession(
    std::unique_ptr<AgentControlSession> session) {
  const std::string space_id = session->space_id();
  std::vector<const void*> windows;
  for (const auto& [window, id] : window_spaces_) {
    if (id == space_id) {
      windows.push_back(window);
    }
  }
  AgentControlSession* raw = session.get();
  // The old session is destroyed after its windows let go of it.
  std::unique_ptr<AgentControlSession> old;
  if (auto it = sessions_.find(space_id); it != sessions_.end()) {
    old = std::move(it->second);
    it->second = std::move(session);
  } else {
    sessions_.emplace(space_id, std::move(session));
  }
  for (const void* window : windows) {
    NotifyWindowChanged(window);
  }
  return raw;
}

void AgentControlService::StopWatching(const std::string& space_id) {
  auto it = sessions_.find(space_id);
  if (it == sessions_.end()) {
    return;
  }
  std::vector<const void*> windows;
  for (const auto& [window, id] : window_spaces_) {
    if (id == space_id) {
      windows.push_back(window);
    }
  }
  std::unique_ptr<AgentControlSession> old = std::move(it->second);
  sessions_.erase(it);
  for (const void* window : windows) {
    NotifyWindowChanged(window);
  }
}

AgentControlSession* AgentControlService::GetSession(
    const std::string& space_id) {
  auto it = sessions_.find(space_id);
  return it == sessions_.end() ? nullptr : it->second.get();
}

void AgentControlService::AttachWindow(const void* window,
                                       const std::string& space_id) {
  auto [it, inserted] = window_spaces_.try_emplace(window, space_id);
  if (!inserted && it->second == space_id) {
    return;
  }
  it->second = space_id;
  NotifyWindowChanged(window);
}

void AgentControlService::DetachWindow(const void* window) {
  if (window_spaces_.erase(window) > 0) {
    NotifyWindowChanged(window);
  }
}

AgentControlSession* AgentControlService::GetSessionForWindow(
    const void* window) {
  auto it = window_spaces_.find(window);
  return it == window_spaces_.end() ? nullptr : GetSession(it->second);
}

base::CallbackListSubscription AgentControlService::RegisterOnWindowChanged(
    WindowCallback callback) {
  return window_callbacks_.Add(std::move(callback));
}

void AgentControlService::NotifyWindowChanged(const void* window) {
  window_callbacks_.Notify(window);
}

bool AgentControlService::MaybeAttachTestWindow(const void* window) {
  if (test_window_attached_) {
    return false;
  }
  if (!test_config_checked_) {
    test_config_checked_ = true;
    std::optional<AgentControlClient::Config> config = ReadTestConfig();
    if (!config) {
      return false;
    }
    const std::string space_id = config->space_id;
    test_geometry_path_ = base::FilePath(
        base::CommandLine::ForCurrentProcess()
            ->GetSwitchValuePath(kTestConfigSwitch)
            .value() +
        ".geometry.json");
    if (!StartWatching(std::move(*config), nullptr)) {
      LOG(ERROR) << "agent control test config: no network factory";
      return false;
    }
    test_space_id_ = space_id;
  }
  if (test_space_id_.empty()) {
    return false;
  }
  test_window_attached_ = true;
  AttachWindow(window, test_space_id_);
  return true;
}

}  // namespace cloud_chrome::agent_control
