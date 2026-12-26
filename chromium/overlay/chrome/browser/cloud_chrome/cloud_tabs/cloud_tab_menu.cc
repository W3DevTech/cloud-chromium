// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_menu.h"

#include <utility>
#include <vector>

#include "base/functional/callback_helpers.h"
#include "base/strings/strcat.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_sessions.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_helper.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_service_factory.h"
#include "chrome/browser/cloud_chrome/cloud_tabs/cloud_tab_targets.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"
#include "chrome/browser/cloud_chrome/machines/paired_credentials.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/grit/generated_resources.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/accelerators/menu_label_accelerator_util.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/menus/simple_menu_model.h"

namespace cloud_chrome::cloud_tabs {
namespace {

// Past the ids of the tab menu's other submenus.
constexpr int kFirstTargetCommandId = 1501;

Profile* ProfileOf(content::WebContents* contents) {
  return Profile::FromBrowserContext(contents->GetBrowserContext());
}

// Why the computer cannot be chosen now, or empty.
std::string UnavailableReason(const std::string& machine_id) {
  if (machine_id == kHostedMachineId) {
    return std::string();
  }
  machines::PairedCredentials* paired =
      machines::MachineRegistry::Get()->CredentialsFor(machine_id);
  return paired ? paired->UnavailableReason() : std::string();
}

// The computer's name, with why it cannot be chosen.
std::u16string TargetName(const std::string& machine_id) {
  // An "&" of the name is no accelerator.
  std::u16string name = ui::EscapeMenuLabelAmpersands(
      base::UTF8ToUTF16(MachineName(machine_id)));
  const std::string reason = UnavailableReason(machine_id);
  if (!reason.empty()) {
    base::StrAppend(&name, {u" (", base::UTF8ToUTF16(reason), u")"});
  }
  return name;
}

bool CanMoveTo(content::WebContents* contents, const std::string& machine_id) {
  return CloudTabHelper::CanMove(ProfileOf(contents),
                                 contents->GetLastCommittedURL(), machine_id);
}

// The choice between computers.
class TargetMenu : public ui::SimpleMenuModel::Delegate,
                   public ui::SimpleMenuModel {
 public:
  TargetMenu(content::WebContents* contents,
             std::vector<std::string> targets,
             base::RepeatingCallback<void(const std::string&)> chosen)
      : ui::SimpleMenuModel(this), chosen_(std::move(chosen)) {
    for (const std::string& id : targets) {
      // What the menu shows is what it was built with.
      enabled_.push_back(CanMoveTo(contents, id) &&
                         UnavailableReason(id).empty());
      AddItem(kFirstTargetCommandId + static_cast<int>(targets_.size()),
              id == kHostedMachineId
                  ? l10n_util::GetStringUTF16(IDS_TAB_CXMENU_CLOUD_TARGET)
                  : TargetName(id));
      targets_.push_back(id);
    }
  }
  ~TargetMenu() override = default;

  // ui::SimpleMenuModel::Delegate:
  bool IsCommandIdEnabled(int command_id) const override {
    return enabled_[command_id - kFirstTargetCommandId];
  }
  void ExecuteCommand(int command_id, int event_flags) override {
    chosen_.Run(targets_[command_id - kFirstTargetCommandId]);
  }

 private:
  const base::RepeatingCallback<void(const std::string&)> chosen_;
  std::vector<std::string> targets_;
  std::vector<bool> enabled_;
};

}  // namespace

std::unique_ptr<ui::SimpleMenuModel> AddCloudTabMenuItem(
    ui::SimpleMenuModel* menu,
    int command_id,
    content::WebContents* contents,
    base::RepeatingCallback<void(const std::string& machine_id)> chosen) {
  if (!contents->GetLastCommittedURL().SchemeIsHTTPOrHTTPS()) {
    return nullptr;
  }
  Profile* profile = ProfileOf(contents);
  CloudTabHelper* cloud = CloudTabHelper::FromWebContents(contents);
  if (cloud) {
    cloud->set_offered_machine_id(std::string());
  }
  const bool moving =
      cloud &&
      (cloud->moving() || cloud->state() == CloudTabHelper::State::kAsking);
  if (cloud && (cloud->showing_cloud() || moving)) {
    const bool own = cloud->machine_id() != kHostedMachineId;
    // A tab of a removed computer can still be opened here.
    if (!own && !IsMachineAllowed(profile, cloud->machine_id())) {
      return nullptr;
    }
    if (cloud->showing_cloud()) {
      // A menu cannot say that the address would not open here; the tab's
      // chip and cards do, and have the button.
      if (cloud->BringBackNote().empty()) {
        menu->AddItemWithStringId(command_id,
                                  IDS_TAB_CXMENU_BRING_BACK_FROM_CLOUD);
      }
    } else if (own) {
      menu->AddItem(command_id,
                    l10n_util::GetStringFUTF16(
                        IDS_TAB_CXMENU_CANCEL_MOVE_TO_COMPUTER,
                        ui::EscapeMenuLabelAmpersands(base::UTF8ToUTF16(
                            MachineName(cloud->machine_id())))));
    } else {
      menu->AddItemWithStringId(command_id,
                                IDS_TAB_CXMENU_CANCEL_MOVE_TO_CLOUD);
    }
    return nullptr;
  }
  const std::vector<std::string> targets = CloudTabTargets(profile);
  if (targets.empty()) {
    return nullptr;
  }
  std::unique_ptr<ui::SimpleMenuModel> submenu;
  if (targets.size() > 1) {
    submenu = std::make_unique<TargetMenu>(contents, targets, std::move(chosen));
    menu->AddSubMenuWithStringId(command_id, IDS_TAB_CXMENU_MOVE_TAB_TO,
                                 submenu.get());
  } else {
    // So that the choice is the one the item names, whatever changes meanwhile.
    CloudTabHelper::CreateForWebContents(contents);
    CloudTabHelper::FromWebContents(contents)->set_offered_machine_id(
        targets.front());
    if (targets.front() == kHostedMachineId) {
      menu->AddItemWithStringId(command_id,
                                IDS_TAB_CXMENU_MOVE_TO_CLOUD_SPACE);
    } else {
      menu->AddItem(command_id, l10n_util::GetStringFUTF16(
                                    IDS_TAB_CXMENU_MOVE_TO_COMPUTER,
                                    TargetName(targets.front())));
    }
  }
  // After the menu has read what was found last: asked again for the next time.
  for (const std::string& id : targets) {
    if (id != kHostedMachineId) {
      if (machines::PairedCredentials* paired =
              machines::MachineRegistry::Get()->CredentialsFor(id)) {
        paired->Probe();
      }
    }
  }
  return submenu;
}

bool IsCloudTabMenuItemEnabled(content::WebContents* contents) {
  CloudTabHelper* cloud = CloudTabHelper::FromWebContents(contents);
  if (cloud && (cloud->showing_cloud() || cloud->moving())) {
    return true;
  }
  const std::vector<std::string> targets =
      CloudTabTargets(ProfileOf(contents));
  // With a choice, the submenu says which cannot be chosen.
  if (targets.size() == 1) {
    return CanMoveTo(contents, targets.front()) &&
           UnavailableReason(targets.front()).empty();
  }
  for (const std::string& id : targets) {
    if (CanMoveTo(contents, id)) {
      return true;
    }
  }
  return false;
}

void RunCloudTabMenuItem(content::WebContents* contents) {
  Profile* profile = ProfileOf(contents);
  CloudTabService* service = CloudTabServiceFactory::GetForProfile(profile);
  if (!service) {
    return;
  }
  CloudTabHelper* cloud = CloudTabHelper::FromWebContents(contents);
  if (cloud &&
      (cloud->moving() || cloud->state() == CloudTabHelper::State::kAsking)) {
    cloud->CancelMove();
    return;
  }
  if (cloud && cloud->showing_cloud()) {
    cloud->BringBack();
    return;
  }
  std::string target = cloud ? cloud->offered_machine_id() : std::string();
  if (target.empty()) {
    const std::vector<std::string> targets = CloudTabTargets(profile);
    if (targets.size() != 1) {
      return;
    }
    target = targets.front();
  }
  CloudTabHelper::CreateForWebContents(contents);
  CloudTabHelper::FromWebContents(contents)->set_machine_id(target);
  service->MoveTab(contents, base::DoNothing());
}

}  // namespace cloud_chrome::cloud_tabs
