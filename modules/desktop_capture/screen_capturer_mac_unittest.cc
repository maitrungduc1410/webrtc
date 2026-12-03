/*
 *  Copyright (c) 2013 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include <ApplicationServices/ApplicationServices.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <thread>
#include <utility>

#include "modules/desktop_capture/desktop_capture_options.h"
#include "modules/desktop_capture/desktop_capturer.h"
#include "modules/desktop_capture/desktop_frame.h"
#include "modules/desktop_capture/desktop_geometry.h"
#include "modules/desktop_capture/desktop_region.h"
#include "modules/desktop_capture/mac/desktop_configuration.h"
#include "modules/desktop_capture/mock_desktop_capturer_callback.h"
#include "modules/desktop_capture/shared_memory.h"
#include "test/gmock.h"
#include "test/gtest.h"

using ::testing::_;
using ::testing::AnyNumber;
using ::testing::AnyOf;
using ::testing::InSequence;

namespace webrtc {

namespace {

constexpr int kTestSharedMemoryId = 123;

class FakeSharedMemory : public SharedMemory {
 public:
  FakeSharedMemory(std::unique_ptr<char[]> buffer, size_t size)
      : SharedMemory(buffer.get(), size, 0, kTestSharedMemoryId),
        buffer_(std::move(buffer)) {}
  ~FakeSharedMemory() override = default;

  FakeSharedMemory(const FakeSharedMemory&) = delete;
  FakeSharedMemory& operator=(const FakeSharedMemory&) = delete;

 private:
  std::unique_ptr<char[]> buffer_;
};

class FakeSharedMemoryFactory : public SharedMemoryFactory {
 public:
  explicit FakeSharedMemoryFactory(int fail_count = 0,
                                   int* failed_allocations = nullptr)
      : fail_count_(fail_count), failed_allocations_(failed_allocations) {}
  ~FakeSharedMemoryFactory() override = default;

  FakeSharedMemoryFactory(const FakeSharedMemoryFactory&) = delete;
  FakeSharedMemoryFactory& operator=(const FakeSharedMemoryFactory&) = delete;

  std::unique_ptr<SharedMemory> CreateSharedMemory(size_t size) override {
    if (fail_count_ > 0) {
      --fail_count_;
      if (failed_allocations_) {
        ++(*failed_allocations_);
      }
      return nullptr;
    }
    return std::make_unique<FakeSharedMemory>(std::make_unique<char[]>(size),
                                              size);
  }

 private:
  int fail_count_;
  int* failed_allocations_;
};

class RawScreenCapturerHelper : public DesktopCapturer {
 public:
  static std::unique_ptr<DesktopCapturer> Create(
      const DesktopCaptureOptions& options) {
    return CreateRawScreenCapturer(options);
  }
};

}  // namespace

class ScreenCapturerMacTest : public ::testing::Test {
 public:
  // Verifies that the whole screen is initially dirty.
  void CaptureDoneCallback1(DesktopCapturer::Result result,
                            std::unique_ptr<DesktopFrame>* frame);

  // Verifies that a rectangle explicitly marked as dirty is propagated
  // correctly.
  void CaptureDoneCallback2(DesktopCapturer::Result result,
                            std::unique_ptr<DesktopFrame>* frame);

 protected:
  void SetUp() override {
    capturer_ = DesktopCapturer::CreateScreenCapturer(
        DesktopCaptureOptions::CreateDefault());
  }

  std::unique_ptr<DesktopCapturer> capturer_;
  MockDesktopCapturerCallback callback_;
};

class ScreenCapturerSckTest : public ScreenCapturerMacTest {
 protected:
  void SetUp() override {
    auto options = DesktopCaptureOptions::CreateDefault();
    options.set_allow_sck_capturer(true);
    capturer_ = DesktopCapturer::CreateScreenCapturer(options);
  }

  std::unique_ptr<DesktopFrame> CaptureNextFrame() {
    std::atomic<DesktopCapturer::Result> result{
        DesktopCapturer::Result::ERROR_TEMPORARY};
    std::unique_ptr<DesktopFrame> captured_frame;
    {
      InSequence s;
      EXPECT_CALL(callback_, OnCaptureResultPtr(
                                 DesktopCapturer::Result::ERROR_TEMPORARY, _))
          .Times(AnyNumber());
      EXPECT_CALL(callback_, OnCaptureResultPtr(
                                 AnyOf(DesktopCapturer::Result::ERROR_PERMANENT,
                                       DesktopCapturer::Result::SUCCESS),
                                 _))
          .WillOnce(
              [&result, &captured_frame](DesktopCapturer::Result res,
                                         std::unique_ptr<DesktopFrame>* frame) {
                result = res;
                if (res == DesktopCapturer::Result::SUCCESS) {
                  captured_frame = std::move(*frame);
                }
              });
    }

    while (result == DesktopCapturer::Result::ERROR_TEMPORARY) {
      capturer_->CaptureFrame();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ::testing::Mock::VerifyAndClearExpectations(&callback_);
    EXPECT_EQ(result, DesktopCapturer::Result::SUCCESS);
    return captured_frame;
  }

  std::unique_ptr<DesktopCapturer> capturer_;
  MockDesktopCapturerCallback callback_;
};

void ScreenCapturerMacTest::CaptureDoneCallback1(
    DesktopCapturer::Result result,
    std::unique_ptr<DesktopFrame>* frame) {
  EXPECT_EQ(result, DesktopCapturer::Result::SUCCESS);

  MacDesktopConfiguration config = MacDesktopConfiguration::GetCurrent(
      MacDesktopConfiguration::BottomLeftOrigin);

  // Verify that the region contains full frame.
  DesktopRegion::Iterator it((*frame)->updated_region());
  EXPECT_TRUE(!it.IsAtEnd() && it.rect().equals(config.pixel_bounds));
}

void ScreenCapturerMacTest::CaptureDoneCallback2(
    DesktopCapturer::Result result,
    std::unique_ptr<DesktopFrame>* frame) {
  EXPECT_EQ(result, DesktopCapturer::Result::SUCCESS);

  MacDesktopConfiguration config = MacDesktopConfiguration::GetCurrent(
      MacDesktopConfiguration::BottomLeftOrigin);
  int width = config.pixel_bounds.width();
  int height = config.pixel_bounds.height();

  EXPECT_EQ(width, (*frame)->size().width());
  EXPECT_EQ(height, (*frame)->size().height());
  EXPECT_TRUE((*frame)->data() != NULL);
  // Depending on the capture method, the screen may be flipped or not, so
  // the stride may be positive or negative.
  // The stride may in theory be larger than the width due to alignment, but in
  // other cases, like window capture, the stride normally matches the monitor
  // resolution whereas the width matches the window region on said monitor.
  // Make no assumptions.
  EXPECT_LE(static_cast<int>(sizeof(uint32_t) * width),
            abs((*frame)->stride()));
}

TEST_F(ScreenCapturerMacTest, Capture) {
  EXPECT_CALL(callback_,
              OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .Times(2)
      .WillOnce([this](DesktopCapturer::Result result,
                       std::unique_ptr<DesktopFrame>* frame) {
        CaptureDoneCallback1(result, frame);
      })
      .WillOnce([this](DesktopCapturer::Result result,
                       std::unique_ptr<DesktopFrame>* frame) {
        CaptureDoneCallback2(result, frame);
      });

  SCOPED_TRACE("");
  capturer_->Start(&callback_);

  // Check that we get an initial full-screen updated.
  capturer_->CaptureFrame();

  // Check that subsequent dirty rects are propagated correctly.
  capturer_->CaptureFrame();
}

TEST_F(ScreenCapturerMacTest, UseSharedBuffers) {
  std::unique_ptr<DesktopFrame> first_frame;
  std::unique_ptr<DesktopFrame> second_frame;
  std::unique_ptr<DesktopFrame> third_frame;
  EXPECT_CALL(callback_,
              OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .Times(3)
      .WillOnce([&first_frame](DesktopCapturer::Result,
                               std::unique_ptr<DesktopFrame>* frame) {
        first_frame = std::move(*frame);
      })
      .WillOnce([&second_frame](DesktopCapturer::Result,
                                std::unique_ptr<DesktopFrame>* frame) {
        second_frame = std::move(*frame);
      })
      .WillOnce([&third_frame](DesktopCapturer::Result,
                               std::unique_ptr<DesktopFrame>* frame) {
        third_frame = std::move(*frame);
      });

  capturer_->Start(&callback_);
  capturer_->SetSharedMemoryFactory(
      std::make_unique<FakeSharedMemoryFactory>());
  capturer_->CaptureFrame();
  capturer_->CaptureFrame();
  // Capture a 3rd frame to verify fixed 2-slot double-buffering reuses the
  // first slot's shared memory buffer.
  capturer_->CaptureFrame();

  ASSERT_TRUE(first_frame);
  ASSERT_TRUE(first_frame->shared_memory());
  EXPECT_EQ(first_frame->shared_memory()->id(), kTestSharedMemoryId);

  ASSERT_TRUE(second_frame);
  ASSERT_TRUE(second_frame->shared_memory());
  EXPECT_EQ(second_frame->shared_memory()->id(), kTestSharedMemoryId);

  ASSERT_TRUE(third_frame);
  ASSERT_TRUE(third_frame->shared_memory());
  EXPECT_EQ(third_frame->shared_memory()->id(), kTestSharedMemoryId);

  EXPECT_NE(first_frame->shared_memory(), second_frame->shared_memory());
  EXPECT_EQ(first_frame->shared_memory(), third_frame->shared_memory());
}

TEST_F(ScreenCapturerMacTest, SharedMemoryAllocationFailure) {
  // Construct the raw ScreenCapturerMac with detect_updated_region enabled (and
  // without DesktopCapturerDifferWrapper) so updated_region() reflects
  // ScreenCapturerMac's internal invalid-region tracking.
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  options.set_detect_updated_region(true);
  std::unique_ptr<DesktopCapturer> capturer =
      RawScreenCapturerHelper::Create(options);
  ASSERT_TRUE(capturer);

  std::unique_ptr<DesktopFrame> recovered_frame;
  {
    InSequence s;
    EXPECT_CALL(callback_,
                OnCaptureResultPtr(DesktopCapturer::Result::ERROR_TEMPORARY, _))
        .WillOnce(
            [](DesktopCapturer::Result, std::unique_ptr<DesktopFrame>* frame) {
              EXPECT_EQ(*frame, nullptr);
            });
    EXPECT_CALL(callback_,
                OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
        .WillOnce([&recovered_frame](DesktopCapturer::Result,
                                     std::unique_ptr<DesktopFrame>* frame) {
          recovered_frame = std::move(*frame);
        });
  }

  capturer->Start(&callback_);
  capturer->SetSharedMemoryFactory(
      std::make_unique<FakeSharedMemoryFactory>(/*fail_count=*/1));
  // First capture fails to allocate shared memory; the invalid region should be
  // preserved for the next capture.
  capturer->CaptureFrame();
  // Next capture succeeds with the same factory and produces a full frame.
  capturer->CaptureFrame();

  ASSERT_TRUE(recovered_frame);
  ASSERT_TRUE(recovered_frame->shared_memory());
  EXPECT_EQ(recovered_frame->shared_memory()->id(), kTestSharedMemoryId);
  DesktopRegion::Iterator it(recovered_frame->updated_region());
  ASSERT_FALSE(it.IsAtEnd());
  EXPECT_TRUE(it.rect().equals(DesktopRect::MakeSize(recovered_frame->size())));
  it.Advance();
  EXPECT_TRUE(it.IsAtEnd());
}

TEST_F(ScreenCapturerSckTest, Capture) {
  if (!CGPreflightScreenCaptureAccess()) {
    GTEST_SKIP()
        << "ScreenCapturerSckTest needs TCC ScreenCapture authorization";
  }

  std::atomic<bool> done{false};
  std::atomic<DesktopCapturer::Result> result{
      DesktopCapturer::Result::ERROR_TEMPORARY};
  InSequence s;
  EXPECT_CALL(callback_,
              OnCaptureResultPtr(DesktopCapturer::Result::ERROR_TEMPORARY, _))
      .Times(AnyNumber());
  EXPECT_CALL(callback_,
              OnCaptureResultPtr(AnyOf(DesktopCapturer::Result::ERROR_PERMANENT,
                                       DesktopCapturer::Result::SUCCESS),
                                 _))
      .WillOnce([this, &result](DesktopCapturer::Result res,
                                std::unique_ptr<DesktopFrame>* frame) {
        result = res;
        if (res == DesktopCapturer::Result::SUCCESS) {
          CaptureDoneCallback1(res, frame);
        }
      });
  SCOPED_TRACE("");
  capturer_->Start(&callback_);

  while (result == DesktopCapturer::Result::ERROR_TEMPORARY) {
    // Check that we get an initial full-screen updated.
    capturer_->CaptureFrame();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_NE(result, DesktopCapturer::Result::ERROR_PERMANENT);

  EXPECT_CALL(callback_,
              OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce([this, &done](auto res, auto frame) {
        CaptureDoneCallback2(res, frame);
        done = true;
      });

  while (!done) {
    // Check that we get an initial full-screen updated.
    capturer_->CaptureFrame();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

TEST_F(ScreenCapturerSckTest, UseSharedBuffers) {
  if (!CGPreflightScreenCaptureAccess()) {
    GTEST_SKIP()
        << "ScreenCapturerSckTest needs TCC ScreenCapture authorization";
  }

  capturer_->Start(&callback_);
  capturer_->SetSharedMemoryFactory(
      std::make_unique<FakeSharedMemoryFactory>());

  std::unique_ptr<DesktopFrame> first_frame = CaptureNextFrame();
  ASSERT_TRUE(first_frame);
  ASSERT_TRUE(first_frame->shared_memory());
  EXPECT_EQ(first_frame->shared_memory()->id(), kTestSharedMemoryId);

  std::unique_ptr<DesktopFrame> second_frame = CaptureNextFrame();
  ASSERT_TRUE(second_frame);
  ASSERT_TRUE(second_frame->shared_memory());
  EXPECT_EQ(second_frame->shared_memory()->id(), kTestSharedMemoryId);
}

TEST_F(ScreenCapturerSckTest, SharedMemoryAllocationFailure) {
  if (!CGPreflightScreenCaptureAccess()) {
    GTEST_SKIP()
        << "ScreenCapturerSckTest needs TCC ScreenCapture authorization";
  }

  int failed_allocations = 0;
  capturer_->Start(&callback_);
  capturer_->SetSharedMemoryFactory(std::make_unique<FakeSharedMemoryFactory>(
      /*fail_count=*/1, &failed_allocations));

  std::unique_ptr<DesktopFrame> recovered_frame = CaptureNextFrame();
  EXPECT_EQ(failed_allocations, 1);
  ASSERT_TRUE(recovered_frame);
  ASSERT_TRUE(recovered_frame->shared_memory());
  EXPECT_EQ(recovered_frame->shared_memory()->id(), kTestSharedMemoryId);
  EXPECT_FALSE(recovered_frame->updated_region().is_empty());
}

}  // namespace webrtc
