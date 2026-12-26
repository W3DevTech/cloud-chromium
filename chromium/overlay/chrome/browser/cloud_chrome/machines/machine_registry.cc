// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/machine_registry.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/cloud_chrome/machines/machine_network.h"
#if BUILDFLAG(IS_LINUX)
#include "chrome/browser/cloud_chrome/machines/machine_host.h"
#endif
#include "chrome/browser/cloud_chrome/machines/machine_wire.h"
#include "chrome/browser/cloud_chrome/machines/paired_credentials.h"
#include "chrome/browser/global_features.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/scoped_user_pref_update.h"

namespace cloud_chrome::machines {
namespace {

// The contract's life of a pairing code.
constexpr base::TimeDelta kCodeLifetime = base::Minutes(5);

std::optional<Machine> ReadMachine(const std::string& id,
                                   const base::Value& value) {
  const base::DictValue* entry = value.GetIfDict();
  if (!entry) {
    return std::nullopt;
  }
  const std::string* name = entry->FindString("name");
  const std::string* host = entry->FindString("host");
  const std::string* device = entry->FindString("deviceId");
  const std::string* key = entry->FindString("key");
  const int port = entry->FindInt("port").value_or(0);
  if (!name || !host || !device || !key || port <= 0 || port > 65535 ||
      !IsAllowedMachineHost(*host)) {
    return std::nullopt;
  }
  Machine machine;
  machine.id = id;
  machine.name = SanitizeMachineName(*name);
  if (machine.name.empty()) {
    machine.name = *host;  // Nothing of the stored name can be seen.
  }
  machine.host = *host;
  machine.port = static_cast<uint16_t>(port);
  machine.device_id = *device;
  machine.encrypted_key = *key;
  machine.last_seen = entry->FindDouble("lastSeen").value_or(0);
  return machine;
}

}  // namespace

Machine::Machine() = default;
Machine::Machine(const Machine&) = default;
Machine& Machine::operator=(const Machine&) = default;
Machine::~Machine() = default;

MachineRegistry::MachineRegistry()
    : MachineRegistry(nullptr, nullptr, TransportFactory()) {}

MachineRegistry::MachineRegistry(PrefService* local_state,
                                 os_crypt_async::OSCryptAsync* os_crypt,
                                 TransportFactory transports)
    : local_state_(local_state),
      os_crypt_(os_crypt),
      transports_(std::move(transports)) {}

MachineRegistry::~MachineRegistry() {
  observers_.Notify(&Observer::OnMachineRegistryDestroyed);
}

// static
MachineRegistry* MachineRegistry::Get() {
  if (!g_browser_process || !g_browser_process->GetFeatures()) {
    return nullptr;
  }
  return g_browser_process->GetFeatures()->machine_registry();
}

// static
void MachineRegistry::RegisterLocalStatePrefs(PrefRegistrySimple* registry) {
  registry->RegisterDictionaryPref(kMachinesPref);
}

PrefService* MachineRegistry::prefs() const {
  return local_state_ ? local_state_.get() : g_browser_process->local_state();
}

std::vector<Machine> MachineRegistry::List() const {
  std::vector<Machine> machines;
  for (const auto [id, value] : prefs()->GetDict(kMachinesPref)) {
    if (std::optional<Machine> machine = ReadMachine(id, value)) {
      machines.push_back(std::move(*machine));
    }
  }
  return machines;
}

bool MachineRegistry::HasPaired() const {
  return prefs()->HasPrefPath(kMachinesPref);
}

std::optional<Machine> MachineRegistry::Find(const std::string& id) const {
  const base::Value* value = prefs()->GetDict(kMachinesPref).Find(id);
  return value ? ReadMachine(id, *value) : std::nullopt;
}

void MachineRegistry::KeepUnanswered(const std::string& code,
                                     Unanswered unanswered) {
  unanswered_.emplace(code, std::move(unanswered));
  forget_unanswered_.Start(FROM_HERE, kCodeLifetime,
                           base::BindOnce(
                               [](MachineRegistry* self) {
                                 self->unanswered_.reset();
                               },
                               base::Unretained(this)));
}

std::optional<MachineRegistry::Unanswered> MachineRegistry::TakeUnanswered(
    const std::string& machine_id,
    const std::string& code) {
  if (!unanswered_ || unanswered_->first != code ||
      unanswered_->second.machine.id != machine_id) {
    return std::nullopt;
  }
  Unanswered unanswered = std::move(unanswered_->second);
  unanswered_.reset();
  forget_unanswered_.Stop();
  return unanswered;
}

void MachineRegistry::Save(const Machine& machine) {
  // An observer may destroy what `machine` is part of.
  const std::string id = machine.id;
  {
    ScopedDictPrefUpdate update(prefs(), kMachinesPref);
    update->Set(machine.id, base::DictValue()
                                .Set("name", machine.name)
                                .Set("host", machine.host)
                                .Set("port", machine.port)
                                .Set("deviceId", machine.device_id)
                                .Set("key", machine.encrypted_key)
                                .Set("lastSeen", machine.last_seen));
  }
  // The old sign-in may be for another address or key.
  if (auto it = credentials_.find(machine.id); it != credentials_.end()) {
    std::unique_ptr<PairedCredentials> old = std::move(it->second);
    credentials_.erase(it);
    old->Abort(old->name() + " was paired again. Try once more.");
  }
  for (Observer& observer : observers_) {
    observer.OnMachinePaired(id);
    observer.OnMachinesChanged();
  }
}

void MachineRegistry::Rename(const std::string& id, const std::string& name) {
  const std::string clean = SanitizeMachineName(name);
  if (clean.empty() || !Find(id)) {
    return;
  }
  {
    ScopedDictPrefUpdate update(prefs(), kMachinesPref);
    update->FindDict(id)->Set("name", clean);
  }
  if (auto it = credentials_.find(id); it != credentials_.end()) {
    it->second->SetName(clean);
  }
  for (Observer& observer : observers_) {
    observer.OnMachinesChanged();
  }
}

void MachineRegistry::SetLastSeen(const std::string& id) {
  if (!Find(id)) {
    return;
  }
  {
    ScopedDictPrefUpdate update(prefs(), kMachinesPref);
    update->FindDict(id)->Set("lastSeen",
                              base::Time::Now().InSecondsFSinceUnixEpoch());
  }
  for (Observer& observer : observers_) {
    observer.OnMachinesChanged();
  }
}

PairedCredentials* MachineRegistry::CredentialsFor(const std::string& id) {
  if (auto it = credentials_.find(id); it != credentials_.end()) {
    return it->second.get();
  }
  std::optional<Machine> machine = Find(id);
  if (!machine) {
    return nullptr;
  }
  auto credentials = std::make_unique<PairedCredentials>(
      this, *machine,
      CreateTransport(machine->host, machine->port, machine->id));
  PairedCredentials* raw = credentials.get();
  credentials_[id] = std::move(credentials);
  return raw;
}

#if BUILDFLAG(IS_LINUX)
MachineHost* MachineRegistry::host() {
  if (!host_) {
    host_ = std::make_unique<MachineHost>();
  }
  return host_.get();
}
#endif

void MachineRegistry::Remove(const std::string& machine_id,
                             base::OnceCallback<void(bool)> done) {
  // An observer may change or destroy the string it was given in.
  const std::string id = machine_id;
  PairedCredentials* credentials = CredentialsFor(id);
  if (!credentials) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(std::move(done), false));
    return;
  }
  std::unique_ptr<PairedCredentials> owned = std::move(credentials_[id]);
  credentials_.erase(id);
  leaving_.push_back(std::move(owned));
  ScopedDictPrefUpdate(prefs(), kMachinesPref)->Remove(id);
  for (Observer& observer : observers_) {
    observer.OnMachineRemoved(id);
    observer.OnMachinesChanged();
  }
  credentials->Leave(base::BindOnce(&MachineRegistry::OnLeft,
                                    weak_factory_.GetWeakPtr(), credentials,
                                    std::move(done)));
}

void MachineRegistry::OnLeft(PairedCredentials* credentials,
                             base::OnceCallback<void(bool)> done,
                             bool told) {
  // Later: this runs inside the object that is dropped.
  for (auto it = leaving_.begin(); it != leaving_.end(); ++it) {
    if (it->get() == credentials) {
      base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE,
                                                                 std::move(*it));
      leaving_.erase(it);
      break;
    }
  }
  std::move(done).Run(told);
}

void MachineRegistry::GetEncryptor(EncryptorCallback callback) {
  os_crypt_async::OSCryptAsync* os_crypt =
      os_crypt_ ? os_crypt_.get() : g_browser_process->os_crypt_async();
  os_crypt->GetInstance(std::move(callback));
}

std::unique_ptr<MachineTransport> MachineRegistry::CreateTransport(
    const std::string& host,
    uint16_t port,
    const std::string& machine_id) {
  if (transports_) {
    return transports_.Run(host, port, machine_id);
  }
  return std::make_unique<MachineNetwork>(host, port, machine_id);
}

}  // namespace cloud_chrome::machines
