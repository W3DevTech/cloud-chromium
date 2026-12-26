// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_SCOPED_LOOPBACK_MACHINES_FOR_TESTING_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_SCOPED_LOOPBACK_MACHINES_FOR_TESTING_H_

#include <optional>

namespace cloud_chrome::machines {

// While one lives, 127.0.0.1 counts as a machine's address, so that tests can
// run machines on this computer. Only test code can link this.
class ScopedLoopbackMachinesForTesting {
 public:
  ScopedLoopbackMachinesForTesting();
  ScopedLoopbackMachinesForTesting(const ScopedLoopbackMachinesForTesting&) =
      delete;
  ScopedLoopbackMachinesForTesting& operator=(
      const ScopedLoopbackMachinesForTesting&) = delete;
  ~ScopedLoopbackMachinesForTesting();

  // Says what the browser finds when it looks for this computer's Tailscale.
  void SetTailscaleOn(std::optional<bool> on);
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_SCOPED_LOOPBACK_MACHINES_FOR_TESTING_H_
