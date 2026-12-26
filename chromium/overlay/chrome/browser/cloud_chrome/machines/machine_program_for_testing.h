// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_PROGRAM_FOR_TESTING_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_PROGRAM_FOR_TESTING_H_

// The real machine program, for browser tests. It is built with
//   infra/machine/build.sh <output> scripts/chromium/machine-test-entry.ts
// and named by CLOUD_CHROME_TEST_MACHINE=<output>.

#include <string>
#include <vector>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/scoped_temp_dir.h"
#include "base/process/process.h"

namespace cloud_chrome::machines {

// One machine's program with a home of its own.
class MachineProgram {
 public:
  MachineProgram();
  MachineProgram(const MachineProgram&) = delete;
  MachineProgram& operator=(const MachineProgram&) = delete;
  ~MachineProgram();

  bool Init(const base::FilePath& program);
  void Start(int port = 0);
  void Stop();
  // Runs a command to its end and gives what it said.
  std::string Run(const std::vector<std::string>& arguments);
  // A new pairing link from `cloudchromium pair`, which then waits.
  std::string Link();
  // Sets how far this machine's clock is ahead.
  void SetClock(int offset_ms);
  // The program, and all that it may see of this computer.
  const base::FilePath& program() const { return program_; }
  base::EnvironmentMap Environment() const;

 private:
  base::FilePath Output(const std::string& name);
  base::Process Launch(const std::vector<std::string>& arguments,
                       const base::FilePath& output);

  base::ScopedTempDir directory_;
  base::FilePath program_;
  base::FilePath browser_;
  base::Process serve_;
  base::Process pairing_;
  int port_ = 0;
  int outputs_ = 0;
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_PROGRAM_FOR_TESTING_H_
