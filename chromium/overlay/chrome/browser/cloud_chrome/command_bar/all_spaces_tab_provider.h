// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_ALL_SPACES_TAB_PROVIDER_H_
#define CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_ALL_SPACES_TAB_PROVIDER_H_

#include <cstddef>
#include <vector>

#include "chrome/browser/cloud_chrome/command_bar/command_bar_provider.h"

namespace cloud_chrome::command_bar {

// Open tabs of the OTHER local Spaces, labelled with the Space name. It
// returns nothing unless the context scope is kAllSpaces, which only the
// explicit All Spaces toggle sets for the open bar; it never reads the
// environment in the default scope, so another Space's titles and URLs are not
// even loaded then. No history of any Space is read, and no favicon is
// requested for these rows (a URL of one Space is not looked up in another
// Space's profile).
class AllSpacesTabProvider : public CommandBarProvider {
 public:
  // Bounds the snapshot that crosses the WebUI boundary.
  static constexpr size_t kMaxRows = 100;

  std::vector<CommandBarRow> Provide(
      const CommandBarProviderContext& context) const override;
};

}  // namespace cloud_chrome::command_bar

#endif  // CHROME_BROWSER_CLOUD_CHROME_COMMAND_BAR_ALL_SPACES_TAB_PROVIDER_H_
