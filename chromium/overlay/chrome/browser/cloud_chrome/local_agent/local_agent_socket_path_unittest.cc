// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/local_agent_socket_path.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/files/scoped_temp_dir.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::local_agent {
namespace {

class LocalAgentSocketPathTest : public testing::Test {
 protected:
  void SetUp() override {
    // Short, so that a socket path fits in it.
    ASSERT_TRUE(temp_.CreateUniqueTempDirUnderPath(base::FilePath("/tmp")));
    environment_.uid = geteuid();
    environment_.max_path_bytes = sizeof(sockaddr_un::sun_path);
    environment_.xdg_runtime_dir = MakeDirectory("x", 0700);
    environment_.run_user_dir = MakeDirectory("r", 0700);
    environment_.tmp_dir = MakeDirectory("t", 0755);
  }

  base::FilePath MakeDirectory(const std::string& name, mode_t mode) {
    const base::FilePath path = temp_.GetPath().Append(name);
    EXPECT_EQ(0, mkdir(path.value().c_str(), 0700));
    EXPECT_EQ(0, chmod(path.value().c_str(), mode));
    return path;
  }

  auto Prepare() {
    return PrepareSocketPath(environment_, base::FilePath("/data/profile"));
  }

  // A socket file at `path`, listening or left behind.
  base::ScopedFD Bind(const base::FilePath& path, bool listening) {
    base::ScopedFD fd(socket(AF_UNIX, SOCK_STREAM, 0));
    struct sockaddr_un address = {};
    address.sun_family = AF_UNIX;
    path.value().copy(address.sun_path, sizeof(address.sun_path) - 1);
    EXPECT_EQ(0, bind(fd.get(), reinterpret_cast<struct sockaddr*>(&address),
                      sizeof(address)));
    if (listening) {
      EXPECT_EQ(0, listen(fd.get(), 1));
    }
    return fd;
  }

  base::ScopedTempDir temp_;
  SocketPathEnvironment environment_;
};

TEST_F(LocalAgentSocketPathTest, PrefersTheRuntimeDirectory) {
  const auto path = Prepare();
  ASSERT_TRUE(path.has_value()) << path.error();
  EXPECT_EQ(environment_.xdg_runtime_dir.Append("cloudchromium"),
            path->DirName());
  EXPECT_EQ("agent-" + BrowserIdFor(base::FilePath("/data/profile")) + ".sock",
            path->BaseName().value());
  struct stat info = {};
  ASSERT_EQ(0, lstat(path->DirName().value().c_str(), &info));
  EXPECT_EQ(0700u, info.st_mode & 07777);
}

TEST_F(LocalAgentSocketPathTest, SkipsParentsOthersCanUse) {
  ASSERT_EQ(0, chmod(environment_.xdg_runtime_dir.value().c_str(), 0750));
  auto path = Prepare();
  ASSERT_TRUE(path.has_value());
  EXPECT_EQ(environment_.run_user_dir.Append("cloudchromium"), path->DirName());

  ASSERT_EQ(0, chmod(environment_.run_user_dir.value().c_str(), 0701));
  path = Prepare();
  ASSERT_TRUE(path.has_value());
  EXPECT_EQ(
      environment_.tmp_dir.Append("cloudchromium-" + std::to_string(geteuid())),
      path->DirName());
}

TEST_F(LocalAgentSocketPathTest, RefusesAnotherOwner) {
  // As seen by a different user, nothing here is private or owned.
  environment_.uid = geteuid() + 1;
  EXPECT_FALSE(Prepare().has_value());
}

TEST_F(LocalAgentSocketPathTest, RefusesAWiderDirectoryAndALink) {
  environment_.xdg_runtime_dir.clear();
  environment_.run_user_dir.clear();
  const base::FilePath ours =
      environment_.tmp_dir.Append("cloudchromium-" + std::to_string(geteuid()));
  ASSERT_EQ(0, mkdir(ours.value().c_str(), 0700));
  ASSERT_EQ(0, chmod(ours.value().c_str(), 0755));
  EXPECT_FALSE(Prepare().has_value());
  // It was left as it was.
  struct stat info = {};
  ASSERT_EQ(0, lstat(ours.value().c_str(), &info));
  EXPECT_EQ(0755u, info.st_mode & 07777);

  ASSERT_EQ(0, rmdir(ours.value().c_str()));
  const base::FilePath target = MakeDirectory("target", 0700);
  ASSERT_TRUE(base::CreateSymbolicLink(target, ours));
  EXPECT_FALSE(Prepare().has_value());
}

TEST_F(LocalAgentSocketPathTest, SkipsAPathThatIsTooLong) {
  environment_.max_path_bytes = 16;
  EXPECT_FALSE(Prepare().has_value());
}

TEST_F(LocalAgentSocketPathTest, RemovesAStaleSocketOnly) {
  const auto first = Prepare();
  ASSERT_TRUE(first.has_value());
  {
    base::ScopedFD left_behind = Bind(*first, /*listening=*/false);
  }
  ASSERT_TRUE(Prepare().has_value());
  EXPECT_FALSE(base::PathExists(*first));

  base::ScopedFD live = Bind(*first, /*listening=*/true);
  EXPECT_FALSE(Prepare().has_value());
  EXPECT_TRUE(base::PathExists(*first));
  live.reset();
  ASSERT_EQ(0, unlink(first->value().c_str()));

  // Anything that is not our socket stays.
  ASSERT_TRUE(base::WriteFile(*first, "not a socket"));
  EXPECT_FALSE(Prepare().has_value());
  EXPECT_TRUE(base::PathExists(*first));
}

}  // namespace
}  // namespace cloud_chrome::local_agent
