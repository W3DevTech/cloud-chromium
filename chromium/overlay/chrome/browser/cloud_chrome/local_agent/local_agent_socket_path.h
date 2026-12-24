// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SOCKET_PATH_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SOCKET_PATH_H_

#include <sys/types.h>

#include <cstddef>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/types/expected.h"

// Where the local agent socket is. All functions touch the file system and run
// on the server's thread.
namespace cloud_chrome::local_agent {

struct SocketPathEnvironment {
  SocketPathEnvironment();
  SocketPathEnvironment(const SocketPathEnvironment&);
  SocketPathEnvironment& operator=(const SocketPathEnvironment&);
  ~SocketPathEnvironment();

  // The values of this process.
  static SocketPathEnvironment FromSystem();

  uid_t uid = 0;
  // Linux: $XDG_RUNTIME_DIR, /run/user/<uid> and /tmp. Empty ones are skipped.
  base::FilePath xdg_runtime_dir;
  base::FilePath run_user_dir;
  base::FilePath tmp_dir;
  // macOS: the per-user temporary directory. When set, the only candidate.
  base::FilePath darwin_temp_dir;
  // Size of sockaddr_un::sun_path, with the terminating NUL.
  size_t max_path_bytes = 0;
};

// The first 12 hex characters of SHA-256 of the user data directory path.
std::string BrowserIdFor(const base::FilePath& user_data_dir);

// Returns the path to bind: creates our directory (0700) under the first usable
// parent and removes a socket left by a crash. The error is a short sentence
// for the Settings page.
base::expected<base::FilePath, std::string> PrepareSocketPath(
    const SocketPathEnvironment& environment,
    const base::FilePath& user_data_dir);

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_LOCAL_AGENT_SOCKET_PATH_H_
