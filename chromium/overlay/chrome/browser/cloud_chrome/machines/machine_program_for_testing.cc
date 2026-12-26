// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/machine_program_for_testing.h"

#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "base/process/launch.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/test/test_timeouts.h"
#include "base/threading/thread_restrictions.h"
#include "base/time/time.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/re2/src/re2/re2.h"

namespace cloud_chrome::machines {
namespace {

std::string Read(const base::FilePath& path) {
  std::string text;
  base::ReadFileToString(path, &text);
  return text;
}

void End(base::Process& process) {
  if (!process.IsValid()) {
    return;
  }
  int code = 0;
  if (!process.WaitForExitWithTimeout(base::Seconds(10), &code)) {
    process.Terminate(1, /*wait=*/true);
  }
  process.Close();
}

}  // namespace

MachineProgram::MachineProgram() = default;

MachineProgram::~MachineProgram() {
  base::ScopedAllowBlockingForTesting blocking;
  base::ScopedAllowBaseSyncPrimitivesForTesting waiting;
  Stop();
  End(pairing_);
}

bool MachineProgram::Init(const base::FilePath& program) {
  base::ScopedAllowBlockingForTesting blocking;
  program_ = program;
  // Short: the control socket's path has a limit.
  if (!directory_.CreateUniqueTempDirUnderPath(base::FilePath("/tmp")) ||
      !base::PathService::Get(base::DIR_EXE, &browser_)) {
    return false;
  }
  browser_ = browser_.AppendASCII("CloudChromium");
  for (const char* name : {"home", "run", "state", "tmp"}) {
    const base::FilePath path = directory_.GetPath().AppendASCII(name);
    if (!base::CreateDirectory(path) ||
        !base::SetPosixFilePermissions(path, 0700)) {
      return false;
    }
  }
  return base::PathExists(program_) && base::PathExists(browser_);
}

void MachineProgram::Start(int port) {
  base::ScopedAllowBlockingForTesting blocking;
  port_ = port;
  serve_ = Launch({"serve"}, Output("serve"));
}

void MachineProgram::Stop() {
  if (!serve_.IsValid()) {
    return;
  }
  Run({"stop"});
  End(serve_);
}

std::string MachineProgram::Run(const std::vector<std::string>& arguments) {
  base::ScopedAllowBlockingForTesting blocking;
  base::ScopedAllowBaseSyncPrimitivesForTesting waiting;
  const base::FilePath output = Output("command");
  base::Process process = Launch(arguments, output);
  int code = 0;
  if (!process.WaitForExitWithTimeout(TestTimeouts::action_max_timeout(),
                                      &code)) {
    process.Terminate(1, /*wait=*/true);
  }
  return Read(output);
}

std::string MachineProgram::Link() {
  base::ScopedAllowBlockingForTesting blocking;
  base::ScopedAllowBaseSyncPrimitivesForTesting waiting;
  End(pairing_);
  std::string link;
  const base::TimeTicks deadline =
      base::TimeTicks::Now() + TestTimeouts::action_max_timeout();
  while (link.empty() && base::TimeTicks::Now() < deadline) {
    const base::FilePath output = Output("pair");
    pairing_ = Launch({"pair"}, output);
    // Until it shows a link, or gave up because the service is not up yet.
    while (base::TimeTicks::Now() < deadline) {
      if (re2::RE2::PartialMatch(Read(output), "(cloudchromium-pair:\\S+)",
                                 &link)) {
        break;
      }
      int code = 0;
      if (pairing_.WaitForExitWithTimeout(base::Milliseconds(100), &code)) {
        break;
      }
    }
  }
  return link;
}

void MachineProgram::SetClock(int offset_ms) {
  base::ScopedAllowBlockingForTesting blocking;
  EXPECT_TRUE(base::WriteFile(directory_.GetPath().AppendASCII("clock"),
                              base::NumberToString(offset_ms)));
}

base::FilePath MachineProgram::Output(const std::string& name) {
  return directory_.GetPath().AppendASCII(
      base::StrCat({name, base::NumberToString(++outputs_), ".log"}));
}

base::EnvironmentMap MachineProgram::Environment() const {
  const base::FilePath& root = directory_.GetPath();
  return {
      {"PATH", "/usr/bin:/bin"},
      {"HOME", root.AppendASCII("home").value()},
      {"XDG_RUNTIME_DIR", root.AppendASCII("run").value()},
      {"XDG_STATE_HOME", root.AppendASCII("state").value()},
      {"TMPDIR", root.AppendASCII("tmp").value()},
      {"CLOUD_CHROME_CHROME_BINARY", browser_.value()},
      {"CC_TEST_CLOCK_OFFSET_FILE", root.AppendASCII("clock").value()},
      {"CC_TEST_PORT", base::NumberToString(port_)},
  };
}

base::Process MachineProgram::Launch(const std::vector<std::string>& arguments,
                                     const base::FilePath& output) {
  base::CommandLine command_line(program_);
  for (const std::string& argument : arguments) {
    command_line.AppendArg(argument);
  }
  base::File file(output,
                  base::File::FLAG_CREATE_ALWAYS | base::File::FLAG_APPEND);
  base::LaunchOptions options;
  // Nothing of this computer's own settings, sessions or folders.
  options.clear_environment = true;
  options.environment = Environment();
  options.fds_to_remap = {{file.GetPlatformFile(), 1},
                          {file.GetPlatformFile(), 2}};
  return base::LaunchProcess(command_line, options);
}

}  // namespace cloud_chrome::machines
