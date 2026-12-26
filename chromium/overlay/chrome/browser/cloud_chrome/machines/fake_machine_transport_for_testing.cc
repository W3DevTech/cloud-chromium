// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/fake_machine_transport_for_testing.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/values.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"

namespace cloud_chrome::machines {
namespace {

class FakeTransport : public MachineTransport {
 public:
  FakeTransport(FakeMachine* machine,
                const std::string& host,
                uint16_t port,
                const std::string& pinned)
      : machine_(machine),
        origin_(base::StrCat(
            {"https://", host, ":", base::NumberToString(port)})),
        pinned_(pinned) {}

  const GURL& origin() const override { return origin_; }
  std::string machine_id() const override {
    return pinned_.empty() ? machine_->id : pinned_;
  }
  bool refused_other_key() const override { return machine_->other_key; }
  void Fetch(const std::string& path,
             const std::string& bearer,
             std::optional<std::string> body,
             base::TimeDelta timeout,
             ResponseCallback callback) override {
    machine_->sent.push_back({path, bearer, body.value_or(std::string())});
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(std::move(callback), machine_->Answer(path)));
  }
  scoped_refptr<network::SharedURLLoaderFactory> loader_factory() override {
    return nullptr;
  }
  network::mojom::NetworkContext* network_context() override { return nullptr; }

 private:
  const raw_ptr<FakeMachine> machine_;
  const GURL origin_;
  const std::string pinned_;
};

std::string Json(base::DictValue value) {
  return base::WriteJson(value).value_or("{}");
}

}  // namespace

FakeMachine::FakeMachine() = default;
FakeMachine::~FakeMachine() = default;

MachineRegistry::TransportFactory FakeMachine::Factory() {
  return base::BindRepeating(
      [](FakeMachine* machine, const std::string& host, uint16_t port,
         const std::string& machine_id) -> std::unique_ptr<MachineTransport> {
        return std::make_unique<FakeTransport>(machine, host, port,
                                               machine_id);
      },
      base::Unretained(this));
}

MachineTransport::Response FakeMachine::Answer(const std::string& path) {
  if (auto it = next.find(path); it != next.end() && !it->second.empty()) {
    MachineTransport::Response response = it->second.front();
    it->second.pop_front();
    return response;
  }
  if (offline || other_key) {
    return {-1, std::string()};
  }
  if (path == "/machine") {
    return {200, Json(base::DictValue()
                          .Set("machineId", id)
                          .Set("name", "Studio Linux")
                          .Set("version", "1.2.3")
                          .Set("protocol", protocol)
                          .Set("viewerProtocol", 1)
                          .Set("timeMs", time_ms)
                          .Set("updateRequired", update_required))};
  }
  if (path == "/pair/redeem") {
    return {200, R"({"deviceId":"3f0f2a3e-7f0e-4c6b-9a53-0c6b1d9e2a11"})"};
  }
  if (path == "/pair/challenge") {
    return {200,
            R"({"challenge":"__79_Pv6-fj39vX08_Lx8O_u7ezr6uno5-bl5OPi4eA",)"
            R"("expiresInMs":30000})"};
  }
  if (path == "/pair/session") {
    // A renewal keeps the token.
    const bool renewal = !sent.back().bearer.empty();
    const std::string token =
        renewal ? sent.back().bearer
                : base::StrCat({"token-", base::NumberToString(++tokens)});
    return {200, Json(base::DictValue()
                          .Set("token", token)
                          .Set("expiresInMs", 3600000)
                          .Set("renewed", renewal)
                          .Set("timeMs", time_ms))};
  }
  if (path == "/pair/leave") {
    return {200, R"({"removed":true,"persisted":true})"};
  }
  return {404, std::string()};
}

void FakeMachine::Next(const std::string& path,
                       int status,
                       const std::string& body) {
  next[path].push_back({status, body});
}

int FakeMachine::Count(const std::string& path) const {
  int count = 0;
  for (const Sent& request : sent) {
    count += request.path == path;
  }
  return count;
}

const FakeMachine::Sent* FakeMachine::Last(const std::string& path) const {
  for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
    if (it->path == path) {
      return &*it;
    }
  }
  return nullptr;
}

}  // namespace cloud_chrome::machines
