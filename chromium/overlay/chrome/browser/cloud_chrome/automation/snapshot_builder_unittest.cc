// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/snapshot_builder.h"

#include <utility>

#include "base/test/test_future.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cloud_chrome::automation {

namespace {

ui::AXTreeUpdate MakeSnapshot() {
  ui::AXTreeUpdate update;
  update.root_id = 1;

  ui::AXNodeData root;
  root.id = 1;
  root.role = ax::mojom::Role::kRootWebArea;
  root.SetName("Example page");
  root.child_ids = {2};

  ui::AXNodeData button;
  button.id = 2;
  button.role = ax::mojom::Role::kButton;
  button.SetName("Continue");
  button.SetValue("ready");

  update.nodes.push_back(std::move(root));
  update.nodes.push_back(std::move(button));
  return update;
}

TEST(SnapshotBuilderTest, CopiesSemanticNodesAndScopesRefsToGeneration) {
  ui::AXTreeUpdate update = MakeSnapshot();

  SnapshotBuilder::Result result = SnapshotBuilder::BuildForTesting(
      update, 7, 10,
      SnapshotBuilder::CrossFramePolicy::kSameOriginDirectDescendants);

  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->generation, 7u);
  EXPECT_EQ(result->root_id, 1);
  EXPECT_EQ(result->cross_frame_policy,
            SnapshotBuilder::CrossFramePolicy::kSameOriginDirectDescendants);
  ASSERT_EQ(result->nodes.size(), 2u);
  EXPECT_EQ(result->nodes[0].ref,
            (SnapshotBuilder::NodeRef{.snapshot_generation = 7, .node_id = 1}));
  EXPECT_EQ(result->nodes[0].name, "Example page");
  ASSERT_EQ(result->nodes[0].child_ids, std::vector<int32_t>({2}));
  EXPECT_EQ(result->nodes[1].name, "Continue");
  EXPECT_EQ(result->nodes[1].value, "ready");
}

TEST(SnapshotBuilderTest, LeavesOutWhatIsInAPasswordField) {
  ui::AXTreeUpdate update = MakeSnapshot();
  update.nodes[0].child_ids = {2, 3};
  ui::AXNodeData password;
  password.id = 3;
  password.role = ax::mojom::Role::kTextField;
  password.AddState(ax::mojom::State::kProtected);
  password.SetName("Password");
  password.SetValue("*******");
  password.child_ids = {4};
  ui::AXNodeData container;
  container.id = 4;
  container.role = ax::mojom::Role::kGenericContainer;
  container.child_ids = {5};
  ui::AXNodeData text;
  text.id = 5;
  text.role = ax::mojom::Role::kStaticText;
  text.SetName("*******");
  update.nodes.push_back(std::move(password));
  update.nodes.push_back(std::move(container));
  update.nodes.push_back(std::move(text));

  SnapshotBuilder::Result result = SnapshotBuilder::BuildForTesting(
      update, 7, 10, SnapshotBuilder::CrossFramePolicy::kAll);

  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->nodes.size(), 5u);
  EXPECT_EQ(result->nodes[1].value, "ready");
  EXPECT_EQ(result->nodes[2].name, "Password");
  EXPECT_EQ(result->nodes[2].value, "");
  EXPECT_EQ(result->nodes[4].name, "");
}

TEST(SnapshotBuilderTest, RejectsUnboundedOrOversizedSnapshots) {
  ui::AXTreeUpdate update = MakeSnapshot();

  SnapshotBuilder::Result zero_limit = SnapshotBuilder::BuildForTesting(
      update, 1, 0, SnapshotBuilder::CrossFramePolicy::kAll);
  ASSERT_FALSE(zero_limit.has_value());
  EXPECT_EQ(zero_limit.error().code,
            SnapshotBuilder::ErrorCode::kInvalidMaxNodes);

  SnapshotBuilder::Result too_small = SnapshotBuilder::BuildForTesting(
      update, 1, 1, SnapshotBuilder::CrossFramePolicy::kAll);
  ASSERT_FALSE(too_small.has_value());
  EXPECT_EQ(too_small.error().code,
            SnapshotBuilder::ErrorCode::kNodeLimitExceeded);

  SnapshotBuilder::Result invalid_generation = SnapshotBuilder::BuildForTesting(
      update, 0, 10, SnapshotBuilder::CrossFramePolicy::kAll);
  ASSERT_FALSE(invalid_generation.has_value());
  EXPECT_EQ(invalid_generation.error().code,
            SnapshotBuilder::ErrorCode::kInvalidGeneration);
}

TEST(SnapshotBuilderTest, RejectsInvalidRequestBeforeWebContentsCall) {
  SnapshotBuilder builder;
  base::test::TestFuture<SnapshotBuilder::Result> null_contents;
  builder.Request(nullptr, 10, base::Seconds(1),
                  SnapshotBuilder::CrossFramePolicy::kAll,
                  null_contents.GetCallback());

  ASSERT_TRUE(null_contents.IsReady());
  SnapshotBuilder::Result result = null_contents.Take();
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, SnapshotBuilder::ErrorCode::kNullWebContents);

  base::test::TestFuture<SnapshotBuilder::Result> invalid_timeout;
  builder.Request(nullptr, 10, base::Seconds(31),
                  SnapshotBuilder::CrossFramePolicy::kAll,
                  invalid_timeout.GetCallback());

  ASSERT_TRUE(invalid_timeout.IsReady());
  EXPECT_EQ(invalid_timeout.Take().error().code,
            SnapshotBuilder::ErrorCode::kInvalidTimeout);
}

}  // namespace

}  // namespace cloud_chrome::automation
