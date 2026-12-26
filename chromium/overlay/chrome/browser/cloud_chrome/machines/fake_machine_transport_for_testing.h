// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_FAKE_MACHINE_TRANSPORT_FOR_TESTING_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_FAKE_MACHINE_TRANSPORT_FOR_TESTING_H_

#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "chrome/browser/cloud_chrome/machines/machine_network.h"
#include "chrome/browser/cloud_chrome/machines/machine_registry.h"
#include "url/gurl.h"

namespace cloud_chrome::machines {

// A machine for unit tests: it answers as the contract's examples do, and
// records what it was sent.
struct FakeMachine {
  struct Sent {
    std::string path;
    std::string bearer;
    std::string body;
  };

  FakeMachine();
  ~FakeMachine();

  MachineRegistry::TransportFactory Factory();
  MachineTransport::Response Answer(const std::string& path);
  // The next request to `path` gets this instead.
  void Next(const std::string& path, int status, const std::string& body);
  int Count(const std::string& path) const;
  const Sent* Last(const std::string& path) const;

  std::string id = "Cd035sdTPUEZ0XNXfkS8MusxP_U1x2yVayD5_P21JB8";
  int protocol = 1;
  double time_ms = 1798675200000;
  bool other_key = false;
  bool offline = false;
  // What /machine then says about its release.
  bool update_required = false;
  int tokens = 0;
  std::vector<Sent> sent;
  std::map<std::string, std::deque<MachineTransport::Response>> next;
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_FAKE_MACHINE_TRANSPORT_FOR_TESTING_H_
