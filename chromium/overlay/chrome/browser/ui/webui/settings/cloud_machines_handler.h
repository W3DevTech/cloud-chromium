// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_MACHINES_HANDLER_H_
#define CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_MACHINES_HANDLER_H_

#include <map>
#include <memory>
#include <string>

#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/cloud_chrome/machines/machine_pairing.h"  // nogncheck
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"  // nogncheck
#include "chrome/browser/cloud_chrome/machines/paired_credentials.h"  // nogncheck
#include "chrome/browser/ui/webui/settings/settings_page_ui_handler.h"
#include "components/prefs/pref_change_registrar.h"

#if BUILDFLAG(IS_LINUX)
#include "chrome/browser/cloud_chrome/machines/machine_host.h"  // nogncheck
#endif

namespace settings {

// Backs chrome://settings/machines: the computers this browser uses and, on
// Linux, letting the person's other browsers use this computer. Only for a
// regular profile. A page an agent has control of gets no answer to anything,
// and nothing is sent to it.
class CloudMachinesHandler
    : public SettingsPageUIHandler,
#if BUILDFLAG(IS_LINUX)
      public cloud_chrome::machines::MachineHost::Observer,
#endif
      public cloud_chrome::machines::MachineRegistry::Observer {
 public:
  CloudMachinesHandler();
  CloudMachinesHandler(const CloudMachinesHandler&) = delete;
  CloudMachinesHandler& operator=(const CloudMachinesHandler&) = delete;
  ~CloudMachinesHandler() override;

  // SettingsPageUIHandler:
  void RegisterMessages() override;
  void OnJavascriptAllowed() override;
  void OnJavascriptDisallowed() override;

 private:
  // Registers `handler` under `message`; it is not run for a page an agent
  // has control of.
  void On(const std::string& message,
          void (CloudMachinesHandler::*handler)(const base::ListValue&));
  void Receive(void (CloudMachinesHandler::*handler)(const base::ListValue&),
               const base::ListValue& args);
  bool Held();
  // Answers the page's request, unless an agent took the page meanwhile.
  void Answer(const std::string& callback, base::DictValue value);

  void HandleGetState(const base::ListValue& args);
  void HandleCheck(const base::ListValue& args);
  void HandlePair(const base::ListValue& args);
  void HandlePairTyped(const base::ListValue& args);
  void HandleConfirm(const base::ListValue& args);
  void HandleCancel(const base::ListValue& args);
  void HandleRename(const base::ListValue& args);
  void HandleRemove(const base::ListValue& args);

  void CheckAll();
  void Check(const std::string& id);
  void OnChecked(const std::string& id, int generation);
  void OnOffer(const std::string& callback,
               bool typed,
               cloud_chrome::machines::MachinePairing::OfferResult offer);
  void OnPaired(const std::string& callback,
                cloud_chrome::machines::MachinePairing::Result result);
  void OnRemoved(const std::string& callback,
                 const std::string& name,
                 bool told);
  void Push();
  base::DictValue BuildState();
  // Stops watching, and withdraws what only this page was waiting for.
  void Stop();

  // cloud_chrome::machines::MachineRegistry::Observer:
  void OnMachinePaired(const std::string& id) override;
  void OnMachineRemoved(const std::string& id) override;
  void OnMachinesChanged() override;
  void OnMachineRegistryDestroyed() override;

#if BUILDFLAG(IS_LINUX)
  void HandleHostRefresh(const base::ListValue& args);
  void HandleHostTurnOn(const base::ListValue& args);
  void HandleHostTurnOff(const base::ListValue& args);
  void HandleHostAddBrowser(const base::ListValue& args);
  void HandleHostCancelCode(const base::ListValue& args);
  void HandleHostRemoveBrowser(const base::ListValue& args);
  base::DictValue BuildHostState();

  // cloud_chrome::machines::MachineHost::Observer:
  void OnMachineHostChanged() override;

  base::ScopedObservation<cloud_chrome::machines::MachineHost,
                          cloud_chrome::machines::MachineHost::Observer>
      host_observation_{this};
#endif

  base::ScopedObservation<cloud_chrome::machines::MachineRegistry,
                          cloud_chrome::machines::MachineRegistry::Observer>
      registry_observation_{this};
  PrefChangeRegistrar prefs_;
  // What the last check of each computer found, and which check of a computer
  // is under way.
  std::map<std::string, cloud_chrome::machines::PairedCredentials::Health>
      health_;
  std::map<std::string, int> checking_;
  int generation_ = 0;
  std::unique_ptr<cloud_chrome::machines::MachinePairing> pairing_;
  base::WeakPtrFactory<CloudMachinesHandler> weak_factory_{this};
};

}  // namespace settings

#endif  // CHROME_BROWSER_UI_WEBUI_SETTINGS_CLOUD_MACHINES_HANDLER_H_
