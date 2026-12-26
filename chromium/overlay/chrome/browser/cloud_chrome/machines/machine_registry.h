// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_REGISTRY_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_REGISTRY_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/timer/timer.h"
#include "build/build_config.h"

class PrefRegistrySimple;
class PrefService;

namespace os_crypt_async {
class Encryptor;
class OSCryptAsync;
}  // namespace os_crypt_async

namespace cloud_chrome::machines {

class MachineHost;
class MachineTransport;
class PairedCredentials;

// One of the person's own computers, as this browser keeps it.
struct Machine {
  Machine();
  Machine(const Machine&);
  Machine& operator=(const Machine&);
  ~Machine();

  std::string id;  // The base64url SHA-256 of its public key.
  std::string name;
  std::string host;
  uint16_t port = 0;
  std::string device_id;  // What it calls this browser.
  // This browser's Ed25519 key for it, encrypted by the OS key store and then
  // base64. The key is never written any other way.
  std::string encrypted_key;
  // Seconds since the Unix epoch of the last sign-in.
  double last_seen = 0;
};

// The pref of the list below.
inline constexpr char kMachinesPref[] = "cloud_chrome.machines";

// The list of own computers, in Local State, so that every profile of this
// browser shares it, and the one set of credentials each of them has.
class MachineRegistry {
 public:
  class Observer : public base::CheckedObserver {
   public:
    // Paired, or paired again: the address or the key may be another.
    virtual void OnMachinePaired(const std::string& id) {}
    virtual void OnMachineRemoved(const std::string& id) {}
    // Anything a list of machines shows.
    virtual void OnMachinesChanged() {}
    // The browser is shutting down: the registry goes before the profiles.
    virtual void OnMachineRegistryDestroyed() {}
  };

  // A redeem request that may have reached its machine and got no answer.
  struct Unanswered {
    Machine machine;
    std::string request;  // Holds the code: never logged.
  };

  using TransportFactory =
      base::RepeatingCallback<std::unique_ptr<MachineTransport>(
          const std::string& host,
          uint16_t port,
          const std::string& machine_id)>;
  using EncryptorCallback =
      base::OnceCallback<void(scoped_refptr<os_crypt_async::Encryptor>)>;

  // The browser's: its Local State, key store and network.
  MachineRegistry();
  // For unit tests.
  MachineRegistry(PrefService* local_state,
                  os_crypt_async::OSCryptAsync* os_crypt,
                  TransportFactory transports);
  MachineRegistry(const MachineRegistry&) = delete;
  MachineRegistry& operator=(const MachineRegistry&) = delete;
  ~MachineRegistry();

  // The registry owned by GlobalFeatures, or null.
  static MachineRegistry* Get();
  static void RegisterLocalStatePrefs(PrefRegistrySimple* registry);

  std::vector<Machine> List() const;
  // True once a computer was paired, also after it was removed.
  bool HasPaired() const;
  std::optional<Machine> Find(const std::string& id) const;

  // Adds a paired machine, or replaces the entry of the same key.
  void Save(const Machine& machine);
  void Rename(const std::string& id, const std::string& name);
  void SetLastSeen(const std::string& id);
  // Forgets the machine at once, then tells it. `done` gets false when the
  // machine could not be told, so that the person removes this browser there.
  void Remove(const std::string& id,
              base::OnceCallback<void(bool machine_told)> done);

  // The one sign-in of `id`; null for an unknown machine.
  PairedCredentials* CredentialsFor(const std::string& id);

#if BUILDFLAG(IS_LINUX)
  // Letting other browsers use this computer. Made on first use; like the
  // list, one for the browser.
  MachineHost* host();
#endif

  void GetEncryptor(EncryptorCallback callback);
  std::unique_ptr<MachineTransport> CreateTransport(
      const std::string& host,
      uint16_t port,
      const std::string& machine_id);

  // Kept in memory for as long as a code lasts, so that pairing with the same
  // code again, also from a new MachinePairing, sends the same key.
  void KeepUnanswered(const std::string& code, Unanswered unanswered);
  // The one kept for this machine and code, which is then forgotten.
  std::optional<Unanswered> TakeUnanswered(const std::string& machine_id,
                                           const std::string& code);

  void AddObserver(Observer* observer) { observers_.AddObserver(observer); }
  void RemoveObserver(Observer* observer) {
    observers_.RemoveObserver(observer);
  }

 private:
  PrefService* prefs() const;
  void OnLeft(PairedCredentials* credentials,
              base::OnceCallback<void(bool)> done,
              bool told);

  const raw_ptr<PrefService> local_state_;
  const raw_ptr<os_crypt_async::OSCryptAsync> os_crypt_;
  const TransportFactory transports_;
  std::map<std::string, std::unique_ptr<PairedCredentials>> credentials_;
  std::optional<std::pair<std::string, Unanswered>> unanswered_;
  base::OneShotTimer forget_unanswered_;
  // Removed machines that are still being told.
  std::vector<std::unique_ptr<PairedCredentials>> leaving_;
#if BUILDFLAG(IS_LINUX)
  std::unique_ptr<MachineHost> host_;
#endif
  base::ObserverList<Observer> observers_;
  base::WeakPtrFactory<MachineRegistry> weak_factory_{this};
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_REGISTRY_H_
