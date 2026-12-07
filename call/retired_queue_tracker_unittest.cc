/*
 *  Copyright 2026 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "call/retired_queue_tracker.h"

#include <optional>

#include "absl/container/flat_hash_map.h"
#include "rtc_base/checks.h"
#include "test/gtest.h"

namespace webrtc {
namespace {

TEST(RetiredQueueTrackerTest, InitialStateHasNothingRetiring) {
  RetiredQueueTracker tracker;
  EXPECT_FALSE(tracker.CurrentlyRetiring().has_value());
}

TEST(RetiredQueueTrackerTest, InOrderDrainsIncludeRetiringSets) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id1 = tracker.BeginDraining();
  const std::optional<RetiredQueueTracker::Retiring> retiring1 =
      tracker.CurrentlyRetiring();
  ASSERT_TRUE(retiring1.has_value());
  EXPECT_FALSE(tracker.DrainedSoFar().Includes(*retiring1));

  const RetiredQueueTracker::QueueId id2 = tracker.BeginDraining();
  const std::optional<RetiredQueueTracker::Retiring> retiring2 =
      tracker.CurrentlyRetiring();
  ASSERT_TRUE(retiring2.has_value());
  EXPECT_FALSE(tracker.DrainedSoFar().Includes(*retiring2));

  tracker.EndDraining(id1);
  EXPECT_TRUE(tracker.DrainedSoFar().Includes(*retiring1));
  EXPECT_FALSE(tracker.DrainedSoFar().Includes(*retiring2));
  EXPECT_TRUE(tracker.CurrentlyRetiring().has_value());

  tracker.EndDraining(id2);
  EXPECT_TRUE(tracker.DrainedSoFar().Includes(*retiring2));
  EXPECT_FALSE(tracker.CurrentlyRetiring().has_value());
}

TEST(RetiredQueueTrackerTest,
     OutOfOrderDrainDoesNotIncludeRetiringUntilEarlierQueuesFinish) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id1 = tracker.BeginDraining();
  const RetiredQueueTracker::QueueId id2 = tracker.BeginDraining();
  const std::optional<RetiredQueueTracker::Retiring> retiring =
      tracker.CurrentlyRetiring();
  ASSERT_TRUE(retiring.has_value());

  // Finishing id2 while id1 is still draining does not satisfy `retiring`.
  tracker.EndDraining(id2);
  EXPECT_FALSE(tracker.DrainedSoFar().Includes(*retiring));
  EXPECT_TRUE(tracker.CurrentlyRetiring().has_value());

  // Finishing id1 marks both id1 and id2 drained.
  tracker.EndDraining(id1);
  EXPECT_TRUE(tracker.DrainedSoFar().Includes(*retiring));
  EXPECT_FALSE(tracker.CurrentlyRetiring().has_value());
}

TEST(RetiredQueueTrackerTest, LaterBeginDrainingDoesNotDelayEarlierRetiring) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id1 = tracker.BeginDraining();
  const std::optional<RetiredQueueTracker::Retiring> retiring =
      tracker.CurrentlyRetiring();
  ASSERT_TRUE(retiring.has_value());

  tracker.BeginDraining();
  tracker.EndDraining(id1);
  EXPECT_TRUE(tracker.DrainedSoFar().Includes(*retiring));
}

TEST(RetiredQueueTrackerTest,
     RetiringAfterFullDrainCycleNotIncludedUntilNewQueueEnds) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id1 = tracker.BeginDraining();
  const RetiredQueueTracker::QueueId id2 = tracker.BeginDraining();
  tracker.EndDraining(id1);
  tracker.EndDraining(id2);
  EXPECT_FALSE(tracker.CurrentlyRetiring().has_value());

  const RetiredQueueTracker::QueueId id3 = tracker.BeginDraining();
  const std::optional<RetiredQueueTracker::Retiring> retiring =
      tracker.CurrentlyRetiring();
  ASSERT_TRUE(retiring.has_value());
  EXPECT_FALSE(tracker.DrainedSoFar().Includes(*retiring));

  tracker.EndDraining(id3);
  EXPECT_TRUE(tracker.DrainedSoFar().Includes(*retiring));
  EXPECT_FALSE(tracker.CurrentlyRetiring().has_value());
}

TEST(RetiredQueueTrackerTest, QueueIdSupportsEqualityAndHashing) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id1 = tracker.BeginDraining();
  const RetiredQueueTracker::QueueId id2 = tracker.BeginDraining();
  EXPECT_EQ(id1, id1);
  EXPECT_NE(id1, id2);

  absl::flat_hash_map<RetiredQueueTracker::QueueId, int> map;
  map.emplace(id1, 1);
  map.emplace(id2, 2);
  EXPECT_EQ(map.at(id1), 1);
  EXPECT_EQ(map.at(id2), 2);
}

#if RTC_DCHECK_IS_ON && GTEST_HAS_DEATH_TEST && !defined(WEBRTC_ANDROID)
TEST(RetiredQueueTrackerDeathTest, EndDrainingTwiceDies) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  tracker.EndDraining(id);
  EXPECT_DEATH(tracker.EndDraining(id), "");
}
#endif  // RTC_DCHECK_IS_ON && GTEST_HAS_DEATH_TEST && !defined(WEBRTC_ANDROID)

}  // namespace
}  // namespace webrtc
