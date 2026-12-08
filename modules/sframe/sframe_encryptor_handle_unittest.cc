/*
 *  Copyright 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "modules/sframe/sframe_encryptor_handle.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "api/make_ref_counted.h"
#include "api/rtc_error.h"
#include "api/scoped_refptr.h"
#include "api/sframe/sframe_types.h"
#include "api/task_queue/task_queue_base.h"
#include "modules/sframe/mock_sframe_media_encryptor.h"
#include "rtc_base/task_queue_for_test.h"
#include "test/gmock.h"
#include "test/gtest.h"
#include "test/run_loop.h"

namespace webrtc {
namespace {

using ::testing::_;
using ::testing::ElementsAreArray;
using ::testing::InSequence;
using ::testing::Return;
using ::testing::SizeIs;

constexpr uint64_t kKeyId = 7;

// Returns a callback that stores the result and stops `run_loop`.
SframeKeyUpdateCallback StoreResult(test::RunLoop& run_loop, RTCError& result) {
  return [&run_loop, &result](RTCError error) {
    EXPECT_EQ(TaskQueueBase::Current(), run_loop.task_queue());
    result = std::move(error);
    run_loop.Quit();
  };
}

TEST(SframeEncryptorHandleTest, SetsKeyOnEncryptorQueue) {
  test::RunLoop run_loop;
  TaskQueueForTest encryptor_queue;
  scoped_refptr<MockSframeMediaEncryptor> encryptor =
      make_ref_counted<MockSframeMediaEncryptor>();
  scoped_refptr<SframeEncryptorHandle> handle = SframeEncryptorHandle::Create(
      run_loop.task_queue(), encryptor_queue.Get(), encryptor);
  const std::vector<uint8_t> key_material(16, 0xab);
  EXPECT_CALL(*encryptor,
              SetEncryptionKey(kKeyId, ElementsAreArray(key_material)))
      .WillOnce([&] {
        EXPECT_TRUE(encryptor_queue.IsCurrent());
        return RTCError::OK();
      });

  RTCError result = RTCError::InternalError("Not called");
  handle->SetEncryptionKey(kKeyId, key_material, StoreResult(run_loop, result));
  run_loop.Run();

  EXPECT_TRUE(result.ok());
}

TEST(SframeEncryptorHandleTest, ReportsKeyUpdateError) {
  test::RunLoop run_loop;
  TaskQueueForTest encryptor_queue;
  scoped_refptr<MockSframeMediaEncryptor> encryptor =
      make_ref_counted<MockSframeMediaEncryptor>();
  scoped_refptr<SframeEncryptorHandle> handle = SframeEncryptorHandle::Create(
      run_loop.task_queue(), encryptor_queue.Get(), encryptor);
  EXPECT_CALL(*encryptor, SetEncryptionKey)
      .WillOnce(Return(RTCError::InternalError("Bad key")));

  RTCError result = RTCError::OK();
  handle->SetEncryptionKey(kKeyId, std::vector<uint8_t>(16, 0xab),
                           StoreResult(run_loop, result));
  run_loop.Run();

  EXPECT_EQ(result.type(), RTCErrorType::INTERNAL_ERROR);
}

TEST(SframeEncryptorHandleTest, KeepsCopyOfKeyMaterial) {
  test::RunLoop run_loop;
  TaskQueueForTest encryptor_queue;
  scoped_refptr<MockSframeMediaEncryptor> encryptor =
      make_ref_counted<MockSframeMediaEncryptor>();
  scoped_refptr<SframeEncryptorHandle> handle = SframeEncryptorHandle::Create(
      run_loop.task_queue(), encryptor_queue.Get(), encryptor);
  const std::vector<uint8_t> expected_key(16, 0xab);
  EXPECT_CALL(*encryptor,
              SetEncryptionKey(kKeyId, ElementsAreArray(expected_key)))
      .WillOnce(Return(RTCError::OK()));

  RTCError result = RTCError::InternalError("Not called");
  {
    std::vector<uint8_t> key_material = expected_key;
    handle->SetEncryptionKey(kKeyId, key_material,
                             StoreResult(run_loop, result));
    key_material.assign(key_material.size(), 0);
  }
  run_loop.Run();

  EXPECT_TRUE(result.ok());
}

TEST(SframeEncryptorHandleTest, AppliesKeyUpdatesInOrder) {
  test::RunLoop run_loop;
  TaskQueueForTest encryptor_queue;
  scoped_refptr<MockSframeMediaEncryptor> encryptor =
      make_ref_counted<MockSframeMediaEncryptor>();
  scoped_refptr<SframeEncryptorHandle> handle = SframeEncryptorHandle::Create(
      run_loop.task_queue(), encryptor_queue.Get(), encryptor);
  InSequence s;
  EXPECT_CALL(*encryptor, SetEncryptionKey(kKeyId, _))
      .WillOnce(Return(RTCError::OK()));
  EXPECT_CALL(*encryptor, SetEncryptionKey(kKeyId + 1, _))
      .WillOnce(Return(RTCError::OK()));

  RTCError first_result = RTCError::InternalError("Not called");
  handle->SetEncryptionKey(
      kKeyId, std::vector<uint8_t>(16, 0xab),
      [&first_result](RTCError error) { first_result = std::move(error); });
  RTCError second_result = RTCError::InternalError("Not called");
  handle->SetEncryptionKey(kKeyId + 1, std::vector<uint8_t>(16, 0xcd),
                           StoreResult(run_loop, second_result));
  run_loop.Run();

  EXPECT_TRUE(first_result.ok());
  EXPECT_TRUE(second_result.ok());
}

TEST(SframeEncryptorHandleTest, ReportsKeyUpdateAfterHandleIsReleased) {
  test::RunLoop run_loop;
  TaskQueueForTest encryptor_queue;
  scoped_refptr<MockSframeMediaEncryptor> encryptor =
      make_ref_counted<MockSframeMediaEncryptor>();
  scoped_refptr<SframeEncryptorHandle> handle = SframeEncryptorHandle::Create(
      run_loop.task_queue(), encryptor_queue.Get(), encryptor);
  EXPECT_CALL(*encryptor, SetEncryptionKey(kKeyId, _))
      .WillOnce(Return(RTCError::OK()));

  bool callback_called = false;
  handle->SetEncryptionKey(
      kKeyId, std::vector<uint8_t>(16, 0xab),
      [&callback_called](RTCError) { callback_called = true; });
  handle = nullptr;
  // Wait for the key update, then run the task it posted to the callback queue.
  encryptor_queue.WaitForPreviouslyPostedTasks();
  run_loop.Flush();

  EXPECT_TRUE(callback_called);
}

TEST(SframeEncryptorHandleTest, ReportsResultOnCallbackQueue) {
  test::RunLoop run_loop;
  TaskQueueForTest encryptor_queue;
  scoped_refptr<MockSframeMediaEncryptor> encryptor =
      make_ref_counted<MockSframeMediaEncryptor>();
  scoped_refptr<SframeEncryptorHandle> handle = SframeEncryptorHandle::Create(
      run_loop.task_queue(), encryptor_queue.Get(), encryptor);
  EXPECT_CALL(*encryptor, SetEncryptionKey(kKeyId, _))
      .WillOnce(Return(RTCError::OK()));

  RTCError result = RTCError::InternalError("Not called");
  TaskQueueForTest caller_queue("Caller");
  caller_queue.SendTask([&] {
    handle->SetEncryptionKey(kKeyId, std::vector<uint8_t>(16, 0xab),
                             StoreResult(run_loop, result));
  });
  run_loop.Run();

  EXPECT_TRUE(result.ok());
}

TEST(SframeEncryptorHandleTest, SynchronousKeyUpdateIsAppliedOnCallingThread) {
  test::RunLoop run_loop;
  TaskQueueForTest encryptor_queue;
  scoped_refptr<MockSframeMediaEncryptor> encryptor =
      make_ref_counted<MockSframeMediaEncryptor>();
  scoped_refptr<SframeEncryptorHandle> handle = SframeEncryptorHandle::Create(
      run_loop.task_queue(), encryptor_queue.Get(), encryptor);
  const std::vector<uint8_t> key_material(16, 0xab);
  EXPECT_CALL(*encryptor,
              SetEncryptionKey(kKeyId, ElementsAreArray(key_material)))
      .WillOnce([&] {
        EXPECT_EQ(TaskQueueBase::Current(), run_loop.task_queue());
        return RTCError::InternalError("Bad key");
      });

  EXPECT_EQ(handle->SetEncryptionKey(kKeyId, key_material).type(),
            RTCErrorType::INTERNAL_ERROR);
}

TEST(SframeEncryptorHandleTest, CanBeReleasedOffCallbackQueue) {
  test::RunLoop run_loop;
  TaskQueueForTest encryptor_queue;
  TaskQueueForTest other_queue("Other");
  scoped_refptr<SframeEncryptorHandle> handle = SframeEncryptorHandle::Create(
      run_loop.task_queue(), encryptor_queue.Get(),
      make_ref_counted<MockSframeMediaEncryptor>());

  other_queue.SendTask([&] { handle = nullptr; });

  EXPECT_EQ(handle, nullptr);
}

TEST(SframeEncryptorHandleTest, EncryptsWithEncryptor) {
  test::RunLoop run_loop;
  TaskQueueForTest encryptor_queue;
  scoped_refptr<MockSframeMediaEncryptor> encryptor =
      make_ref_counted<MockSframeMediaEncryptor>();
  scoped_refptr<SframeEncryptorHandle> handle = SframeEncryptorHandle::Create(
      run_loop.task_queue(), encryptor_queue.Get(), encryptor);
  const std::vector<uint8_t> frame = {1, 2, 3};
  const std::vector<uint8_t> additional_data = {4, 5};
  std::vector<uint8_t> encrypted_frame(8);
  EXPECT_CALL(*encryptor, Encrypt(ElementsAreArray(frame),
                                  ElementsAreArray(additional_data),
                                  SizeIs(encrypted_frame.size())))
      .WillOnce(Return(5));

  RTCErrorOr<size_t> result =
      handle->Encrypt(frame, additional_data, encrypted_frame);

  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result.value(), 5u);
}

TEST(SframeEncryptorHandleTest, GetsMaxCiphertextByteSizeOfEncryptor) {
  test::RunLoop run_loop;
  TaskQueueForTest encryptor_queue;
  scoped_refptr<MockSframeMediaEncryptor> encryptor =
      make_ref_counted<MockSframeMediaEncryptor>();
  scoped_refptr<SframeEncryptorHandle> handle = SframeEncryptorHandle::Create(
      run_loop.task_queue(), encryptor_queue.Get(), encryptor);
  EXPECT_CALL(*encryptor, GetMaxCiphertextByteSize(10)).WillOnce(Return(43));

  EXPECT_EQ(handle->GetMaxCiphertextByteSize(10), 43u);
}

}  // namespace
}  // namespace webrtc
