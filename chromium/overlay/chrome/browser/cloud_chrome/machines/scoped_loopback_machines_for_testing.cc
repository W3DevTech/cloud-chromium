// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/scoped_loopback_machines_for_testing.h"

#include "chrome/browser/cloud_chrome/machines/machine_wire.h"

namespace cloud_chrome::machines {

ScopedLoopbackMachinesForTesting::ScopedLoopbackMachinesForTesting() {
  MachineTestOverrides::SetLoopbackAllowed(true);
  MachineTestOverrides::SetTailscaleOn(true);
}

ScopedLoopbackMachinesForTesting::~ScopedLoopbackMachinesForTesting() {
  MachineTestOverrides::SetLoopbackAllowed(false);
  MachineTestOverrides::SetTailscaleOn(std::nullopt);
}

void ScopedLoopbackMachinesForTesting::SetTailscaleOn(std::optional<bool> on) {
  MachineTestOverrides::SetTailscaleOn(on);
}

}  // namespace cloud_chrome::machines
