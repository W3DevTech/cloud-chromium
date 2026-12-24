// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_socket_path.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "base/environment.h"
#include "base/files/scoped_file.h"
#include "base/posix/eintr_wrapper.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "build/build_config.h"
#include "crypto/hash.h"

namespace cloud_chrome::local_agent {

namespace {

constexpr char kDirectoryName[] = "cloudchromium";

// A runtime directory is only used when it is private to the user.
bool IsPrivateRuntimeParent(const base::FilePath& path, uid_t uid) {
  struct stat info = {};
  return path.IsAbsolute() && lstat(path.value().c_str(), &info) == 0 &&
         S_ISDIR(info.st_mode) && info.st_uid == uid &&
         (info.st_mode & 0077) == 0;
}

// Creates `path` as 0700, or accepts it as it is when it already is a real 0700
// directory of the user. Permissions of an existing one are never changed.
bool EnsureOwnDirectory(const base::FilePath& path, uid_t uid) {
  if (mkdir(path.value().c_str(), 0700) == 0) {
    // The umask may have taken bits away from a directory made just now.
    if (chmod(path.value().c_str(), 0700) != 0) {
      return false;
    }
  } else if (errno != EEXIST) {
    return false;
  }
  struct stat info = {};
  return lstat(path.value().c_str(), &info) == 0 && S_ISDIR(info.st_mode) &&
         info.st_uid == uid && (info.st_mode & 07777) == 0700;
}

// Removes a socket nobody listens on. False when something else is there.
bool ClearStaleSocket(const base::FilePath& path, uid_t uid) {
  struct stat info = {};
  if (lstat(path.value().c_str(), &info) != 0) {
    return errno == ENOENT;
  }
  if (!S_ISSOCK(info.st_mode) || info.st_uid != uid) {
    return false;
  }
  base::ScopedFD probe(socket(AF_UNIX, SOCK_STREAM, 0));
  if (!probe.is_valid()) {
    return false;
  }
  struct sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  if (path.value().size() >= sizeof(address.sun_path)) {
    return false;
  }
  path.value().copy(address.sun_path, sizeof(address.sun_path) - 1);
  if (HANDLE_EINTR(connect(probe.get(),
                           reinterpret_cast<struct sockaddr*>(&address),
                           sizeof(address))) == 0) {
    return false;  // Something is listening. Leave it alone.
  }
  return errno == ECONNREFUSED && unlink(path.value().c_str()) == 0;
}

}  // namespace

SocketPathEnvironment::SocketPathEnvironment() = default;
SocketPathEnvironment::SocketPathEnvironment(const SocketPathEnvironment&) =
    default;
SocketPathEnvironment& SocketPathEnvironment::operator=(
    const SocketPathEnvironment&) = default;
SocketPathEnvironment::~SocketPathEnvironment() = default;

// static
SocketPathEnvironment SocketPathEnvironment::FromSystem() {
  SocketPathEnvironment environment;
  environment.uid = geteuid();
  environment.max_path_bytes = sizeof(sockaddr_un::sun_path);
#if BUILDFLAG(IS_MAC)
  char buffer[1024] = {};
  const size_t length =
      confstr(_CS_DARWIN_USER_TEMP_DIR, buffer, sizeof(buffer));
  if (length > 0 && length <= sizeof(buffer)) {
    environment.darwin_temp_dir = base::FilePath(buffer);
  }
#else
  if (std::optional<std::string> value =
          base::Environment::Create()->GetVar("XDG_RUNTIME_DIR")) {
    environment.xdg_runtime_dir = base::FilePath(*value);
  }
  environment.run_user_dir = base::FilePath(
      base::StrCat({"/run/user/", base::NumberToString(environment.uid)}));
  environment.tmp_dir = base::FilePath("/tmp");
#endif
  return environment;
}

std::string BrowserIdFor(const base::FilePath& user_data_dir) {
  return base::HexEncodeLower(crypto::hash::Sha256(user_data_dir.value()))
      .substr(0, 12);
}

base::expected<base::FilePath, std::string> PrepareSocketPath(
    const SocketPathEnvironment& environment,
    const base::FilePath& user_data_dir) {
  const std::string name =
      base::StrCat({"agent-", BrowserIdFor(user_data_dir), ".sock"});
  std::vector<base::FilePath> directories;
  if (!environment.darwin_temp_dir.empty()) {
    directories.push_back(environment.darwin_temp_dir.Append(kDirectoryName));
  } else {
    for (const base::FilePath& parent :
         {environment.xdg_runtime_dir, environment.run_user_dir}) {
      if (!parent.empty() && IsPrivateRuntimeParent(parent, environment.uid)) {
        directories.push_back(parent.Append(kDirectoryName));
      }
    }
    if (!environment.tmp_dir.empty()) {
      directories.push_back(environment.tmp_dir.Append(base::StrCat(
          {kDirectoryName, "-", base::NumberToString(environment.uid)})));
    }
  }
  for (const base::FilePath& directory : directories) {
    const base::FilePath path = directory.Append(name);
    if (path.value().size() + 1 > environment.max_path_bytes ||
        !EnsureOwnDirectory(directory, environment.uid)) {
      continue;
    }
    if (!ClearStaleSocket(path, environment.uid)) {
      return base::unexpected("Something else is using " + path.value() + ".");
    }
    return path;
  }
  return base::unexpected(
      std::string("No private folder for the connection is available."));
}

}  // namespace cloud_chrome::local_agent
