// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_PROVIDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_PROVIDER_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/time/time.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_cloud_tabs.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_environment.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_item.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_lease_policy.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_matching.h"
#include "chrome/browser/cloud_chrome/command_bar/command_bar_move.h"

namespace cloud_chrome::command_bar {

// A provider row before the service ranks it and assigns its opaque token.
// `item.id` is empty; `tab_id` is meaningful only for kOpenTab rows.
struct CommandBarRow {
  CommandBarItem item;
  int32_t tab_id = 0;
  // Destination and navigation transition for suggestion rows; empty/0
  // otherwise. Kept out of CommandBarItem: the page never receives or supplies
  // them, the service resolves them from its token table.
  std::string url;
  uint32_t transition = 0;
  // Suggestion rows only: `url` is an allowlisted chrome:// page that is
  // exactly what the person typed. The only way a chrome:// destination is
  // ever executable; re-checked when the row runs.
  bool typed_destination = false;
  std::string route_space;
  // kCloudTab rows only: what activating the row opens. Resolved by the
  // service from its token table; the page never sees or supplies it.
  CloudViewerTarget cloud;
  // kMoveDestination rows only: the destination as rendered. Resolved by the
  // service from its token table; the page never sees or supplies it.
  MoveDestinationRef move;
  // Lower ranks first; only compared within one provider's rows.
  int score = 0;
  base::Time last_active;
};

// What a provider may read to produce rows. Providers are synchronous and
// stateless; they read the environment and facts and nothing else.
struct CommandBarProviderContext {
  raw_ptr<const CommandBarEnvironment> environment;
  raw_ptr<const CommandBarLeaseFacts> facts;
  // The window's own Space. Providers never produce another Space's tabs or
  // lease state.
  raw_ptr<const std::string> current_space_id;
  CommandBarScope scope;
  raw_ptr<const CommandBarQuery> query;
  // The newest cloud tab result of this show, or null when no cloud source is
  // running (the cloud rows flag is off) or it has not answered yet.
  raw_ptr<const CloudTabsResult> cloud_tabs = nullptr;
  // The Move state of this show, or null when there is no Move source.
  raw_ptr<const MoveSessionView> move = nullptr;
  // What the person typed, unmodified. Only used to recognise a typed chrome://
  // address (BuildSuggestionRows); empty when there is none.
  std::string_view typed_text;
};

class CommandBarProvider {
 public:
  virtual ~CommandBarProvider() = default;
  virtual std::vector<CommandBarRow> Provide(
      const CommandBarProviderContext& context) const = 0;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_COMMAND_BAR_PROVIDER_H_
