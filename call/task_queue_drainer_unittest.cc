/*
 *  Copyright 2026 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "call/task_queue_drainer.h"

#include <atomic>
#include <memory>
#include <utility>

#include "absl/functional/any_invocable.h"
#include "api/location.h"
#include "api/task_queue/default_task_queue_factory.h"
#include "api/task_queue/task_queue_base.h"
#include "api/task_queue/task_queue_factory.h"
#include "api/units/time_delta.h"
#include "api/units/timestamp.h"
#include "rtc_base/checks.h"
#include "rtc_base/event.h"
#include "rtc_base/platform_thread.h"
#include "test/gtest.h"
#include "test/run_loop.h"
#include "test/time_controller/simulated_time_controller.h"

namespace webrtc {
namespace {

// Wraps a real TaskQueueBase to observe when and on which queue Delete() runs.
class DeleteObservingTaskQueue final : public TaskQueueBase {
 public:
  DeleteObservingTaskQueue(
      std::unique_ptr<TaskQueueBase, TaskQueueDeleter> delegate,
      absl::AnyInvocable<void()> on_delete)
      : delegate_(std::move(delegate)), on_delete_(std::move(on_delete)) {}

  void Delete() override {
    delegate_.reset();
    if (on_delete_) {
      on_delete_();
    }
    delete this;
  }

 protected:
  void PostTaskImpl(absl::AnyInvocable<void() &&> task,
                    const PostTaskTraits& /*traits*/,
                    const Location& location) override {
    delegate_->PostTask(std::move(task), location);
  }

  void PostDelayedTaskImpl(absl::AnyInvocable<void() &&> /*task*/,
                           TimeDelta /*delay*/,
                           const PostDelayedTaskTraits& /*traits*/,
                           const Location& /*location*/) override {
    RTC_CHECK_NOTREACHED();
  }

 private:
  std::unique_ptr<TaskQueueBase, TaskQueueDeleter> delegate_;
  absl::AnyInvocable<void()> on_delete_;
};

TEST(TaskQueueDrainerTest, RetireReturnsImmediatelyAndDeletesAsynchronously) {
  test::RunLoop loop;
  std::unique_ptr<TaskQueueFactory> factory = CreateDefaultTaskQueueFactory();
  TaskQueueDrainer drainer(*loop.task_queue());

  Event task_started;
  Event allow_task_to_finish;
  Event queue_deleted;
  std::atomic<bool> task_finished{false};
  std::atomic<int> deleted_count{0};

  std::unique_ptr<TaskQueueBase, TaskQueueDeleter> queue(
      new DeleteObservingTaskQueue(
          factory->CreateTaskQueue("RetiredQueue",
                                   TaskQueueFactory::Priority::kNormal),
          [&] {
            EXPECT_TRUE(loop.task_queue()->IsCurrent());
            deleted_count.fetch_add(1);
            queue_deleted.Set();
          }));

  queue->PostTask([&] {
    task_started.Set();
    allow_task_to_finish.Wait(Event::kForever);
    task_finished.store(true);
  });
  ASSERT_TRUE(task_started.Wait(TimeDelta::Seconds(5)));

  // Retire() must not block on the in-flight task.
  drainer.Retire(std::move(queue));
  EXPECT_FALSE(task_finished.load());
  EXPECT_EQ(deleted_count.load(), 0);

  allow_task_to_finish.Set();

  // Pump the owning loop until the bounced cleanup task deletes the queue.
  while (!queue_deleted.Wait(TimeDelta::Millis(10))) {
    loop.Flush();
  }
  EXPECT_TRUE(task_finished.load());
  EXPECT_EQ(deleted_count.load(), 1);
}

TEST(TaskQueueDrainerTest, DestructorDrainsMultipleRetiredQueues) {
  std::unique_ptr<TaskQueueFactory> factory = CreateDefaultTaskQueueFactory();

  constexpr int kNumQueues = 3;
  std::atomic<int> started_count{0};
  Event all_started;
  Event start_destructor;
  Event allow_finish(/*manual_reset=*/true, /*initially_signaled=*/false);
  std::atomic<int> tasks_finished{0};
  std::atomic<int> deleted_count{0};
  Event destructor_started;
  Event destructor_finished;

  PlatformThread owner_thread = PlatformThread::SpawnJoinable(
      [&] {
        test::RunLoop loop;
        {
          TaskQueueDrainer drainer(*loop.task_queue());
          for (int i = 0; i < kNumQueues; ++i) {
            std::unique_ptr<TaskQueueBase, TaskQueueDeleter> queue(
                new DeleteObservingTaskQueue(
                    factory->CreateTaskQueue(
                        "MultiQueue", TaskQueueFactory::Priority::kNormal),
                    [&] {
                      EXPECT_TRUE(loop.task_queue()->IsCurrent());
                      deleted_count.fetch_add(1);
                    }));
            queue->PostTask([&] {
              if (started_count.fetch_add(1) + 1 == kNumQueues) {
                all_started.Set();
              }
              allow_finish.Wait(Event::kForever);
              tasks_finished.fetch_add(1);
            });
            drainer.Retire(std::move(queue));
          }
          start_destructor.Wait(Event::kForever);
          destructor_started.Set();
        }
        destructor_finished.Set();
      },
      "DrainerOwnerThread");

  EXPECT_TRUE(all_started.Wait(TimeDelta::Seconds(5)));
  start_destructor.Set();
  EXPECT_TRUE(destructor_started.Wait(TimeDelta::Seconds(5)));
  // Destructor must block until all retired queues finish their in-flight work.
  EXPECT_FALSE(destructor_finished.Wait(TimeDelta::Millis(50)));
  EXPECT_EQ(tasks_finished.load(), 0);

  allow_finish.Set();
  EXPECT_TRUE(destructor_finished.Wait(TimeDelta::Seconds(5)));
  EXPECT_EQ(tasks_finished.load(), kNumQueues);
  EXPECT_EQ(deleted_count.load(), kNumQueues);
  owner_thread.Finalize();
}

TEST(TaskQueueDrainerTest, TaskPostedAfterRetireIsHandledSafely) {
  test::RunLoop loop;
  std::unique_ptr<TaskQueueFactory> factory = CreateDefaultTaskQueueFactory();
  TaskQueueDrainer drainer(*loop.task_queue());

  Event task_started;
  Event allow_task_to_finish;
  Event queue_deleted;
  std::atomic<int> deleted_count{0};

  std::unique_ptr<TaskQueueBase, TaskQueueDeleter> queue(
      new DeleteObservingTaskQueue(
          factory->CreateTaskQueue("PostAfterRetireQueue",
                                   TaskQueueFactory::Priority::kNormal),
          [&] {
            EXPECT_TRUE(loop.task_queue()->IsCurrent());
            deleted_count.fetch_add(1);
            queue_deleted.Set();
          }));
  TaskQueueBase* raw_queue = queue.get();

  queue->PostTask([&] {
    task_started.Set();
    allow_task_to_finish.Wait(Event::kForever);
    // Post another task after Retire() has already posted the flush task.
    raw_queue->PostTask([] {});
  });
  ASSERT_TRUE(task_started.Wait(TimeDelta::Seconds(5)));

  drainer.Retire(std::move(queue));
  allow_task_to_finish.Set();

  while (!queue_deleted.Wait(TimeDelta::Millis(10))) {
    loop.Flush();
  }
  EXPECT_EQ(deleted_count.load(), 1);
}

TEST(TaskQueueDrainerTest, WorksWithSimulatedTimeController) {
  GlobalSimulatedTimeController time_controller(Timestamp::Millis(1000));
  TaskQueueDrainer drainer(*time_controller.GetMainThread());

  std::atomic<int> deleted_count{0};
  bool task_ran = false;

  std::unique_ptr<TaskQueueBase, TaskQueueDeleter> queue(
      new DeleteObservingTaskQueue(
          time_controller.GetTaskQueueFactory()->CreateTaskQueue(
              "SimRetiredQueue", TaskQueueFactory::Priority::kNormal),
          [&] {
            EXPECT_TRUE(time_controller.GetMainThread()->IsCurrent());
            deleted_count.fetch_add(1);
          }));

  queue->PostTask([&] { task_ran = true; });
  drainer.Retire(std::move(queue));
  EXPECT_FALSE(task_ran);
  EXPECT_EQ(deleted_count.load(), 0);

  time_controller.AdvanceTime(TimeDelta::Zero());
  EXPECT_TRUE(task_ran);
  EXPECT_EQ(deleted_count.load(), 1);
}

}  // namespace
}  // namespace webrtc
