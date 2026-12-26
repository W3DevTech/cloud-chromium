// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/webui/settings/cloud_machines_handler.h"

#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/i18n/time_formatting.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/cloud_browsing.h"
#include "chrome/browser/cloud_chrome/machines/machine_network.h"  // nogncheck
#include "chrome/browser/cloud_chrome/spaces/space_browser_service.h"  // nogncheck
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/pref_names.h"
#include "content/public/browser/web_ui.h"
#include "net/base/network_interfaces.h"
#include "ui/base/l10n/time_format.h"

namespace settings {

namespace {

using cloud_chrome::machines::Machine;
using cloud_chrome::machines::MachinePairing;
using cloud_chrome::machines::MachineRegistry;
using cloud_chrome::machines::PairedCredentials;
using State = PairedCredentials::Health::State;

// A string argument, or empty.
std::string Text(const base::ListValue& args, size_t at) {
  return at < args.size() && args[at].is_string() ? args[at].GetString()
                                                  : std::string();
}

const char* Id(State state) {
  switch (state) {
    case State::kConnected:
      return "connected";
    case State::kOffline:
      return "offline";
    case State::kNeedsUpdate:
      return "update";
    case State::kRemovedThere:
      return "removed";
    case State::kOtherComputer:
      return "other";
    case State::kTailscaleOff:
      return "tailscale";
    case State::kProblem:
      return "problem";
  }
}

}  // namespace

CloudMachinesHandler::CloudMachinesHandler() = default;

CloudMachinesHandler::~CloudMachinesHandler() {
  Stop();
}

void CloudMachinesHandler::RegisterMessages() {
  On("cloudMachinesGetState", &CloudMachinesHandler::HandleGetState);
  On("cloudMachinesCheck", &CloudMachinesHandler::HandleCheck);
  On("cloudMachinesPair", &CloudMachinesHandler::HandlePair);
  On("cloudMachinesPairTyped", &CloudMachinesHandler::HandlePairTyped);
  On("cloudMachinesConfirm", &CloudMachinesHandler::HandleConfirm);
  On("cloudMachinesCancel", &CloudMachinesHandler::HandleCancel);
  On("cloudMachinesRename", &CloudMachinesHandler::HandleRename);
  On("cloudMachinesRemove", &CloudMachinesHandler::HandleRemove);
#if BUILDFLAG(IS_LINUX)
  On("cloudMachinesHostRefresh", &CloudMachinesHandler::HandleHostRefresh);
  On("cloudMachinesHostTurnOn", &CloudMachinesHandler::HandleHostTurnOn);
  On("cloudMachinesHostTurnOff", &CloudMachinesHandler::HandleHostTurnOff);
  On("cloudMachinesHostAddBrowser",
     &CloudMachinesHandler::HandleHostAddBrowser);
  On("cloudMachinesHostCancelCode",
     &CloudMachinesHandler::HandleHostCancelCode);
  On("cloudMachinesHostRemoveBrowser",
     &CloudMachinesHandler::HandleHostRemoveBrowser);
#endif
}

void CloudMachinesHandler::On(
    const std::string& message,
    void (CloudMachinesHandler::*handler)(const base::ListValue&)) {
  web_ui()->RegisterMessageCallback(
      message, base::BindRepeating(&CloudMachinesHandler::Receive,
                                   base::Unretained(this), handler));
}

void CloudMachinesHandler::Receive(
    void (CloudMachinesHandler::*handler)(const base::ListValue&),
    const base::ListValue& args) {
  if (Held() || !MachineRegistry::Get()) {
    return;
  }
  AllowJavascript();
  (this->*handler)(args);
}

bool CloudMachinesHandler::Held() {
  return cloud_chrome::spaces::SpaceBrowserService::IsAgentHeldContents(
      web_ui()->GetWebContents());
}

void CloudMachinesHandler::Answer(const std::string& callback,
                                  base::DictValue value) {
  if (IsJavascriptAllowed() && !Held()) {
    ResolveJavascriptCallback(base::Value(callback), value);
  }
}

void CloudMachinesHandler::OnJavascriptAllowed() {
  MachineRegistry* registry = MachineRegistry::Get();
  if (!registry) {
    return;
  }
  registry_observation_.Observe(registry);
  prefs_.Init(Profile::FromWebUI(web_ui())->GetPrefs());
  prefs_.Add(prefs::kCloudChromeBrowsingEnabled,
             base::BindRepeating(&CloudMachinesHandler::Push,
                                 base::Unretained(this)));
#if BUILDFLAG(IS_LINUX)
  host_observation_.Observe(registry->host());
#endif
}

void CloudMachinesHandler::OnJavascriptDisallowed() {
  Stop();
}

void CloudMachinesHandler::Stop() {
  weak_factory_.InvalidateWeakPtrs();
  registry_observation_.Reset();
  prefs_.Reset();
  checking_.clear();
  health_.clear();
  // The code in it goes with it.
  pairing_.reset();
#if BUILDFLAG(IS_LINUX)
  if (host_observation_.IsObserving()) {
    cloud_chrome::machines::MachineHost* host = host_observation_.GetSource();
    host_observation_.Reset();
    // No page shows the code any more.
    if (!host->HasObservers()) {
      host->CancelCode();
    }
  }
#endif
}

void CloudMachinesHandler::HandleGetState(const base::ListValue& args) {
  const std::string callback = Text(args, 0);
  CheckAll();
#if BUILDFLAG(IS_LINUX)
  MachineRegistry::Get()->host()->Refresh();
#endif
  if (IsJavascriptAllowed() && !Held()) {
    ResolveJavascriptCallback(base::Value(callback), BuildState());
  }
}

void CloudMachinesHandler::HandleCheck(const base::ListValue&) {
  CheckAll();
  Push();
}

void CloudMachinesHandler::HandlePair(const base::ListValue& args) {
  const std::string callback = Text(args, 0);
  pairing_ = std::make_unique<MachinePairing>(MachineRegistry::Get());
  pairing_->Start(Text(args, 1),
                  base::BindOnce(&CloudMachinesHandler::OnOffer,
                                 weak_factory_.GetWeakPtr(), callback,
                                 /*typed=*/false));
}

void CloudMachinesHandler::HandlePairTyped(const base::ListValue& args) {
  const std::string callback = Text(args, 0);
  pairing_ = std::make_unique<MachinePairing>(MachineRegistry::Get());
  pairing_->StartTyped(Text(args, 1), Text(args, 2),
                       base::BindOnce(&CloudMachinesHandler::OnOffer,
                                      weak_factory_.GetWeakPtr(), callback,
                                      /*typed=*/true));
}

void CloudMachinesHandler::OnOffer(const std::string& callback,
                                   bool typed,
                                   MachinePairing::OfferResult offer) {
  if (!offer.has_value()) {
    pairing_.reset();
    Answer(callback, base::DictValue().Set("error", offer.error()));
    return;
  }
  Answer(callback, base::DictValue()
                       .Set("name", offer->name)
                       .Set("address", offer->host)
                       .Set("known", offer->known)
                       // Only without the link is there something to compare.
                       .Set("id", typed ? offer->short_id : std::string()));
}

void CloudMachinesHandler::HandleConfirm(const base::ListValue& args) {
  const std::string callback = Text(args, 0);
  if (!pairing_) {
    Answer(callback, base::DictValue()
                         .Set("error", "Get a new pairing link and start again.")
                         .Set("expired", true));
    return;
  }
  // What the other computer calls this browser.
  pairing_->Confirm(
      base::StrCat({net::GetHostName(), ", CloudChromium"}),
      base::BindOnce(&CloudMachinesHandler::OnPaired,
                     weak_factory_.GetWeakPtr(), callback));
}

void CloudMachinesHandler::OnPaired(const std::string& callback,
                                    MachinePairing::Result result) {
  if (!result.has_value()) {
    // With a dead code there is nothing to try again with.
    Answer(callback, base::DictValue()
                         .Set("error", result.error())
                         .Set("expired", pairing_ && pairing_->code_refused()));
    return;
  }
  pairing_.reset();
  Answer(callback, base::DictValue().Set("name", result->name));
}

void CloudMachinesHandler::HandleCancel(const base::ListValue&) {
  pairing_.reset();
}

void CloudMachinesHandler::HandleRename(const base::ListValue& args) {
  MachineRegistry::Get()->Rename(Text(args, 0), Text(args, 1));
}

void CloudMachinesHandler::HandleRemove(const base::ListValue& args) {
  const std::string callback = Text(args, 0);
  const std::string id = Text(args, 1);
  const std::optional<Machine> machine = MachineRegistry::Get()->Find(id);
  if (!machine) {
    return;
  }
  MachineRegistry::Get()->Remove(
      id, base::BindOnce(&CloudMachinesHandler::OnRemoved,
                         weak_factory_.GetWeakPtr(), callback, machine->name));
}

void CloudMachinesHandler::OnRemoved(const std::string& callback,
                                     const std::string& name,
                                     bool told) {
  Answer(callback, base::DictValue().Set("name", name).Set("told", told));
}

void CloudMachinesHandler::CheckAll() {
  for (const Machine& machine : MachineRegistry::Get()->List()) {
    Check(machine.id);
  }
}

void CloudMachinesHandler::Check(const std::string& id) {
  if (checking_.contains(id)) {
    return;
  }
  PairedCredentials* credentials = MachineRegistry::Get()->CredentialsFor(id);
  if (!credentials) {
    return;
  }
  checking_[id] = ++generation_;
  credentials->Check(base::BindOnce(&CloudMachinesHandler::OnChecked,
                                    weak_factory_.GetWeakPtr(), id,
                                    generation_));
}

void CloudMachinesHandler::OnChecked(const std::string& id, int generation) {
  const auto it = checking_.find(id);
  if (it == checking_.end() || it->second != generation) {
    return;
  }
  checking_.erase(it);
  if (PairedCredentials* credentials =
          MachineRegistry::Get()->CredentialsFor(id)) {
    health_[id] = credentials->health();
    Push();
  }
}

void CloudMachinesHandler::OnMachinePaired(const std::string& id) {
  health_.erase(id);
  checking_.erase(id);
  Check(id);
}

void CloudMachinesHandler::OnMachineRemoved(const std::string& id) {
  health_.erase(id);
  checking_.erase(id);
}

void CloudMachinesHandler::OnMachinesChanged() {
  Push();
}

void CloudMachinesHandler::OnMachineRegistryDestroyed() {
  registry_observation_.Reset();
#if BUILDFLAG(IS_LINUX)
  host_observation_.Reset();
#endif
}

void CloudMachinesHandler::Push() {
  if (IsJavascriptAllowed() && !Held() && MachineRegistry::Get()) {
    FireWebUIListener("cloud-machines-changed", BuildState());
  }
}

base::DictValue CloudMachinesHandler::BuildState() {
  base::DictValue state;
  state.Set("refusal", cloud_chrome::machines::OwnMachinesRefusal());
  base::ListValue computers;
  for (const Machine& machine : MachineRegistry::Get()->List()) {
    const auto found = health_.find(machine.id);
    const bool known = found != health_.end();
    computers.Append(
        base::DictValue()
            .Set("id", machine.id)
            .Set("name", machine.name)
            .Set("address", machine.host)
            .Set("state", known ? Id(found->second.state) : "connecting")
            .Set("label",
                 known ? PairedCredentials::Label(found->second.state)
                          : "Connecting\u2026")
            .Set("detail", known ? found->second.detail : std::string()));
  }
  state.Set("computers", std::move(computers));
  state.Set("cloudBrowsing", cloud_chrome::IsCloudBrowsingEnabled(
                                 Profile::FromWebUI(web_ui())));
#if BUILDFLAG(IS_LINUX)
  state.Set("host", BuildHostState());
#endif
  return state;
}

#if BUILDFLAG(IS_LINUX)

void CloudMachinesHandler::HandleHostRefresh(const base::ListValue&) {
  MachineRegistry::Get()->host()->Refresh();
}

void CloudMachinesHandler::HandleHostTurnOn(const base::ListValue&) {
  MachineRegistry::Get()->host()->TurnOn();
}

void CloudMachinesHandler::HandleHostTurnOff(const base::ListValue&) {
  MachineRegistry::Get()->host()->TurnOff();
}

void CloudMachinesHandler::HandleHostAddBrowser(const base::ListValue&) {
  MachineRegistry::Get()->host()->AddBrowser();
}

void CloudMachinesHandler::HandleHostCancelCode(const base::ListValue&) {
  MachineRegistry::Get()->host()->CancelCode();
}

void CloudMachinesHandler::HandleHostRemoveBrowser(
    const base::ListValue& args) {
  MachineRegistry::Get()->host()->RemoveBrowser(Text(args, 0));
}

void CloudMachinesHandler::OnMachineHostChanged() {
  Push();
}

base::DictValue CloudMachinesHandler::BuildHostState() {
  using Busy = cloud_chrome::machines::MachineHost::Busy;
  const auto& host = MachineRegistry::Get()->host()->state();
  const char* busy = "";
  switch (host.busy) {
    case Busy::kNone:
      break;
    case Busy::kTurningOn:
      busy = "turningOn";
      break;
    case Busy::kTurningOff:
      busy = "turningOff";
      break;
    case Busy::kAddingBrowser:
      busy = "adding";
      break;
    case Busy::kRemoving:
      busy = "removing";
      break;
  }
  base::ListValue steps;
  for (const std::string& step : host.steps) {
    steps.Append(step);
  }
  base::ListValue problems;
  for (const std::string& problem : host.problems) {
    problems.Append(problem);
  }
  base::ListValue browsers;
  for (const auto& browser : host.browsers) {
    browsers.Append(
        base::DictValue()
            .Set("id", browser.id)
            .Set("name", browser.name)
            .Set("detail",
                 base::StrCat(
                     {browser.login, " \u00b7 last used ",
                      base::UTF16ToUTF8(base::TimeFormatShortDateAndTime(
                          base::Time::FromMillisecondsSinceUnixEpoch(
                              browser.last_used_ms)))})));
  }
  base::DictValue state;
  state.Set("known", host.known);
  state.Set("hasProgram", host.has_program);
  state.Set("running", host.running);
  state.Set("name", host.name);
  state.Set("address", host.address);
  state.Set("busy", busy);
  state.Set("steps", std::move(steps));
  state.Set("problems", std::move(problems));
  state.Set("browsers", std::move(browsers));
  state.Set("paired", host.paired);
  if (host.code) {
    state.Set("code", base::DictValue()
                          .Set("link", host.code->link)
                          .Set("code", host.code->code)
                          .Set("address", host.code->address)
                          .Set("id", host.code->id_start)
                          .Set("expires",
                               ui::TimeFormat::Simple(
                                   ui::TimeFormat::FORMAT_DURATION,
                                   ui::TimeFormat::LENGTH_LONG,
                                   base::Minutes(host.code->minutes))));
  }
  return state;
}

#endif  // BUILDFLAG(IS_LINUX)

}  // namespace settings
