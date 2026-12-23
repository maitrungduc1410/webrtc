/*
 *  Copyright (c) 2013 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include <cstddef>
#include <memory>

#include "modules/desktop_capture/desktop_capture_options.h"
#include "modules/desktop_capture/desktop_capturer.h"
#include "modules/desktop_capture/desktop_frame.h"
#include "modules/desktop_capture/desktop_geometry.h"
#include "modules/desktop_capture/desktop_region.h"
#include "modules/desktop_capture/mock_desktop_capturer_callback.h"
#include "modules/desktop_capture/shared_memory.h"
#include "rtc_base/logging.h"  // IWYU pragma: keep
#include "test/gmock.h"
#include "test/gtest.h"

#if defined(WEBRTC_USE_X11)
#include <poll.h>

#include <cstdint>

#include "modules/desktop_capture/rgba_color.h"
#include "modules/desktop_capture/screen_drawer.h"
#include "modules/desktop_capture/test_utils.h"
#endif  // defined(WEBRTC_USE_X11)

#if defined(WEBRTC_WIN)
#include "modules/desktop_capture/win/screen_capturer_win_directx.h"
#endif  // defined(WEBRTC_WIN)

using ::testing::_;

constexpr int kTestSharedMemoryId = 123;

namespace webrtc {

class ScreenCapturerTest : public ::testing::Test {
 public:
  void SetUp() override {
    capturer_ = DesktopCapturer::CreateScreenCapturer(
        DesktopCaptureOptions::CreateDefault());
    ASSERT_TRUE(capturer_);
  }

 protected:
#if defined(WEBRTC_WIN)
  // Enable allow_directx_capturer in DesktopCaptureOptions, but let
  // DesktopCapturer::CreateScreenCapturer decide whether a DirectX capturer
  // should be used.
  void MaybeCreateDirectxCapturer() {
    DesktopCaptureOptions options(DesktopCaptureOptions::CreateDefault());
    options.set_allow_directx_capturer(true);
    capturer_ = DesktopCapturer::CreateScreenCapturer(options);
  }

  bool CreateDirectxCapturer() {
    if (!ScreenCapturerWinDirectx::IsSupported()) {
      RTC_LOG(LS_WARNING) << "Directx capturer is not supported";
      return false;
    }

    MaybeCreateDirectxCapturer();
    return true;
  }
#endif  // defined(WEBRTC_WIN)

  std::unique_ptr<DesktopCapturer> capturer_;
  MockDesktopCapturerCallback callback_;
};

class FakeSharedMemory : public SharedMemory {
 public:
  FakeSharedMemory(char* buffer, size_t size)
      : SharedMemory(buffer, size, 0, kTestSharedMemoryId), buffer_(buffer) {}
  ~FakeSharedMemory() override { delete[] buffer_; }

  FakeSharedMemory(const FakeSharedMemory&) = delete;
  FakeSharedMemory& operator=(const FakeSharedMemory&) = delete;

 private:
  char* buffer_;
};

class FakeSharedMemoryFactory : public SharedMemoryFactory {
 public:
  FakeSharedMemoryFactory() {}
  ~FakeSharedMemoryFactory() override {}

  FakeSharedMemoryFactory(const FakeSharedMemoryFactory&) = delete;
  FakeSharedMemoryFactory& operator=(const FakeSharedMemoryFactory&) = delete;

  std::unique_ptr<SharedMemory> CreateSharedMemory(size_t size) override {
    return std::unique_ptr<SharedMemory>(
        new FakeSharedMemory(new char[size], size));
  }
};

ACTION_P(SaveUniquePtrArg, dest) {
  *dest = std::move(*arg1);
}

// TODO(bugs.webrtc.org/12950): Re-enable when libc++ issue is fixed.
#if defined(WEBRTC_LINUX) && defined(MEMORY_SANITIZER)
#define MAYBE_GetScreenListAndSelectScreen DISABLED_GetScreenListAndSelectScreen
#else
#define MAYBE_GetScreenListAndSelectScreen GetScreenListAndSelectScreen
#endif
TEST_F(ScreenCapturerTest, MAYBE_GetScreenListAndSelectScreen) {
  DesktopCapturer::SourceList screens;
  EXPECT_TRUE(capturer_->GetSourceList(&screens));
  for (const auto& screen : screens) {
    EXPECT_TRUE(capturer_->SelectSource(screen.id));
  }
}

// Flaky on Linux. See: crbug.com/webrtc/7830
#if defined(WEBRTC_LINUX)
#define MAYBE_StartCapturer DISABLED_StartCaptuerer
#else
#define MAYBE_StartCapturer StartCapturer
#endif
TEST_F(ScreenCapturerTest, MAYBE_StartCapturer) {
  capturer_->Start(&callback_);
}

#if defined(WEBRTC_LINUX)
#define MAYBE_Capture DISABLED_Capture
#else
#define MAYBE_Capture Capture
#endif
TEST_F(ScreenCapturerTest, MAYBE_Capture) {
  // Assume that Start() treats the screen as invalid initially.
  std::unique_ptr<DesktopFrame> frame;
  EXPECT_CALL(callback_,
              OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce(SaveUniquePtrArg(&frame));

  capturer_->Start(&callback_);
  capturer_->CaptureFrame();

  ASSERT_TRUE(frame);
  EXPECT_GT(frame->size().width(), 0);
  EXPECT_GT(frame->size().height(), 0);
  EXPECT_GE(frame->stride(),
            frame->size().width() * DesktopFrame::kBytesPerPixel);
  EXPECT_TRUE(frame->shared_memory() == nullptr);

  // Verify that the region contains whole screen.
  EXPECT_FALSE(frame->updated_region().is_empty());
  DesktopRegion::Iterator it(frame->updated_region());
  ASSERT_TRUE(!it.IsAtEnd());
  EXPECT_TRUE(it.rect().equals(DesktopRect::MakeSize(frame->size())));
  it.Advance();
  EXPECT_TRUE(it.IsAtEnd());
}

#if defined(WEBRTC_WIN) || (defined(WEBRTC_MAC) && !defined(WEBRTC_IOS))

TEST_F(ScreenCapturerTest, UseSharedBuffers) {
  std::unique_ptr<DesktopFrame> frame;
  EXPECT_CALL(callback_,
              OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce(SaveUniquePtrArg(&frame));

  capturer_->Start(&callback_);
  capturer_->SetSharedMemoryFactory(
      std::unique_ptr<SharedMemoryFactory>(new FakeSharedMemoryFactory()));
  capturer_->CaptureFrame();

  ASSERT_TRUE(frame);
  ASSERT_TRUE(frame->shared_memory());
  EXPECT_EQ(frame->shared_memory()->id(), kTestSharedMemoryId);
}

#endif  // defined(WEBRTC_WIN) || (defined(WEBRTC_MAC) && !defined(WEBRTC_IOS))

#if defined(WEBRTC_WIN)

TEST_F(ScreenCapturerTest, GdiIsDefault) {
  std::unique_ptr<DesktopFrame> frame;
  EXPECT_CALL(callback_,
              OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce(SaveUniquePtrArg(&frame));

  capturer_->Start(&callback_);
  capturer_->CaptureFrame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->capturer_id(), DesktopCapturerId::kScreenCapturerWinGdi);
}

TEST_F(ScreenCapturerTest, UseDirectxCapturer) {
  if (!CreateDirectxCapturer()) {
    return;
  }

  std::unique_ptr<DesktopFrame> frame;
  EXPECT_CALL(callback_,
              OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce(SaveUniquePtrArg(&frame));

  capturer_->Start(&callback_);
  capturer_->CaptureFrame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->capturer_id(), DesktopCapturerId::kScreenCapturerWinDirectx);
}

TEST_F(ScreenCapturerTest, UseDirectxCapturerWithSharedBuffers) {
  if (!CreateDirectxCapturer()) {
    return;
  }

  std::unique_ptr<DesktopFrame> frame;
  EXPECT_CALL(callback_,
              OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce(SaveUniquePtrArg(&frame));

  capturer_->Start(&callback_);
  capturer_->SetSharedMemoryFactory(
      std::unique_ptr<SharedMemoryFactory>(new FakeSharedMemoryFactory()));
  capturer_->CaptureFrame();
  ASSERT_TRUE(frame);
  ASSERT_TRUE(frame->shared_memory());
  EXPECT_EQ(frame->shared_memory()->id(), kTestSharedMemoryId);
  EXPECT_EQ(frame->capturer_id(), DesktopCapturerId::kScreenCapturerWinDirectx);
}

#endif  // defined(WEBRTC_WIN)

#if defined(WEBRTC_USE_X11)

TEST(ScreenCapturerX11DamageTest, SharedXDisplayExposesValidFdAndEvents) {
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  if (!options.x_display()) {
    GTEST_SKIP() << "X11 display is not available.";
  }
  EXPECT_GE(options.x_display()->fd(), 0);
  options.x_display()->ProcessPendingXEvents();
  EXPECT_FALSE(options.x_display()->HasPendingEvents());
}

TEST(ScreenCapturerX11DamageTest,
     UpdateNotificationsReArmsDamageAndPreservesPixels) {
  if (DesktopCapturer::IsRunningUnderWayland()) {
    GTEST_SKIP() << "X11 screen capturer is not used under Wayland.";
  }
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  if (!options.x_display()) {
    GTEST_SKIP() << "X11 display is not available.";
  }
  std::unique_ptr<ScreenDrawer> drawer = ScreenDrawer::Create();
  if (!drawer || drawer->DrawableRegion().width() < 128 ||
      drawer->DrawableRegion().height() < 128) {
    GTEST_SKIP() << "ScreenDrawer is not available or too small.";
  }

  drawer->Clear();
  drawer->WaitForPendingDraws();

  options.set_use_update_notifications(true);
  std::unique_ptr<DesktopCapturer> capturer =
      DesktopCapturer::CreateScreenCapturer(options);
  ASSERT_TRUE(capturer);

  MockDesktopCapturerCallback callback;
  std::unique_ptr<DesktopFrame> frame;
  EXPECT_CALL(callback, OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillRepeatedly(SaveUniquePtrArg(&frame));

  auto wait_for_damage_event = [&options]() {
    if (options.x_display()->HasPendingEvents()) {
      return true;
    }
    pollfd pfd = {
        .fd = options.x_display()->fd(), .events = POLLIN, .revents = 0};
    for (int attempt = 0; attempt < 10; ++attempt) {
      if (poll(&pfd, 1, 100) > 0 && options.x_display()->HasPendingEvents()) {
        return true;
      }
    }
    return false;
  };

  const DesktopVector origin = drawer->DrawableRegion().top_left();
  const DesktopRect rect_a =
      DesktopRect::MakeXYWH(origin.x() + 16, origin.y() + 16, 32, 32);
  const DesktopRect rect_b =
      DesktopRect::MakeXYWH(origin.x() + 80, origin.y() + 16, 32, 32);
  const DesktopVector center_a(rect_a.left() + 16, rect_a.top() + 16);
  const DesktopVector center_b(rect_b.left() + 16, rect_b.top() + 16);
  const RgbaColor color_a(0x11, 0x22, 0xcc);
  const RgbaColor color_b(0x33, 0xbb, 0x11);
  const RgbaColor color_c(0xdd, 0xaa, 0x22);

  capturer->Start(&callback);

  // Initial full-screen capture must clear and flush XDamage so subsequent
  // draws trigger XDamageNotify on the X11 socket.
  capturer->CaptureFrame();
  ASSERT_TRUE(frame);
  EXPECT_FALSE(frame->updated_region().is_empty());
  options.x_display()->ProcessPendingXEvents();
  EXPECT_FALSE(options.x_display()->HasPendingEvents());

  // First draw: verifies XDamage armed after frame 1 and HasPendingEvents()
  // becomes true on damage.
  drawer->DrawRectangle(rect_a, color_a);
  drawer->WaitForPendingDraws();
  EXPECT_TRUE(wait_for_damage_event());

  capturer->CaptureFrame();
  ASSERT_TRUE(frame);
  DesktopRegion intersection_a(frame->updated_region());
  intersection_a.IntersectWith(rect_a);
  EXPECT_FALSE(intersection_a.is_empty());
  EXPECT_EQ(RgbaColor(frame->GetFrameDataAtPos(center_a)), color_a);

  // Second draw in a disjoint rect rotates back to the first queue slot:
  // SynchronizeFrame() must copy untouched rect_a from the previous frame.
  drawer->DrawRectangle(rect_b, color_b);
  drawer->WaitForPendingDraws();
  EXPECT_TRUE(wait_for_damage_event());

  capturer->CaptureFrame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(RgbaColor(frame->GetFrameDataAtPos(center_b)), color_b);
  EXPECT_EQ(RgbaColor(frame->GetFrameDataAtPos(center_a)), color_a);

  // Third draw overwrites rect_a while leaving rect_b untouched across the
  // next queue rotation.
  drawer->DrawRectangle(rect_a, color_c);
  drawer->WaitForPendingDraws();
  EXPECT_TRUE(wait_for_damage_event());

  capturer->CaptureFrame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(RgbaColor(frame->GetFrameDataAtPos(center_a)), color_c);
  EXPECT_EQ(RgbaColor(frame->GetFrameDataAtPos(center_b)), color_b);
}

TEST(ScreenCapturerX11ZeroCopyTest, CapturesValidFrameAndOutlivesCapturer) {
  if (DesktopCapturer::IsRunningUnderWayland()) {
    GTEST_SKIP() << "X11 screen capturer is not used under Wayland.";
  }
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  if (!options.x_display()) {
    GTEST_SKIP() << "X11 display is not available.";
  }
  options.set_x11_zero_copy_shm(true);

  std::unique_ptr<DesktopCapturer> capturer =
      DesktopCapturer::CreateScreenCapturer(options);
  ASSERT_TRUE(capturer);

  MockDesktopCapturerCallback callback;
  std::unique_ptr<DesktopFrame> frame;
  EXPECT_CALL(callback, OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce(SaveUniquePtrArg(&frame));

  capturer->Start(&callback);
  capturer->CaptureFrame();

  ASSERT_TRUE(frame);
  EXPECT_GT(frame->size().width(), 0);
  EXPECT_GT(frame->size().height(), 0);
  EXPECT_GE(frame->stride(),
            frame->size().width() * DesktopFrame::kBytesPerPixel);
  EXPECT_FALSE(frame->updated_region().is_empty());

  // Destroying the capturer while the wrapped SHM frame is still alive must
  // keep the shared memory mapping readable and intact until the frame dies.
  std::unique_ptr<DesktopFrame> copy_before(BasicDesktopFrame::CopyOf(*frame));
  capturer.reset();
  std::unique_ptr<DesktopFrame> copy_after(BasicDesktopFrame::CopyOf(*frame));
  EXPECT_TRUE(DesktopFrameDataEquals(*copy_before, *copy_after));
}

TEST(ScreenCapturerX11ZeroCopyTest, UpdateNotificationsCapturesFrames) {
  if (DesktopCapturer::IsRunningUnderWayland()) {
    GTEST_SKIP() << "X11 screen capturer is not used under Wayland.";
  }
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  if (!options.x_display()) {
    GTEST_SKIP() << "X11 display is not available.";
  }
  options.set_use_update_notifications(true);
  options.set_x11_zero_copy_shm(true);

  std::unique_ptr<DesktopCapturer> capturer =
      DesktopCapturer::CreateScreenCapturer(options);
  ASSERT_TRUE(capturer);

  MockDesktopCapturerCallback callback;
  std::unique_ptr<DesktopFrame> frame1;
  std::unique_ptr<DesktopFrame> frame2;
  EXPECT_CALL(callback, OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce(SaveUniquePtrArg(&frame1))
      .WillOnce(SaveUniquePtrArg(&frame2));

  capturer->Start(&callback);
  capturer->CaptureFrame();
  ASSERT_TRUE(frame1);
  EXPECT_FALSE(frame1->updated_region().is_empty());
  const DesktopSize first_size = frame1->size();
  frame1.reset();

  capturer->CaptureFrame();
  ASSERT_TRUE(frame2);
  EXPECT_TRUE(first_size.equals(frame2->size()));
}

TEST(ScreenCapturerX11ZeroCopyTest, FallsBackToCopyWhenPreviousFrameHeld) {
  if (DesktopCapturer::IsRunningUnderWayland()) {
    GTEST_SKIP() << "X11 screen capturer is not used under Wayland.";
  }
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  if (!options.x_display()) {
    GTEST_SKIP() << "X11 display is not available.";
  }
  options.set_x11_zero_copy_shm(true);

  std::unique_ptr<DesktopCapturer> capturer =
      DesktopCapturer::CreateScreenCapturer(options);
  ASSERT_TRUE(capturer);

  MockDesktopCapturerCallback callback;
  std::unique_ptr<DesktopFrame> frame0;
  std::unique_ptr<DesktopFrame> frame1;
  std::unique_ptr<DesktopFrame> frame2;
  std::unique_ptr<DesktopFrame> frame3;
  EXPECT_CALL(callback, OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce(SaveUniquePtrArg(&frame0))
      .WillOnce(SaveUniquePtrArg(&frame1))
      .WillOnce(SaveUniquePtrArg(&frame2))
      .WillOnce(SaveUniquePtrArg(&frame3));

  capturer->Start(&callback);
  // Verify zero-copy actually engaged: releasing the first frame and capturing
  // again must reuse the same XShm buffer (unlike the 2-slot fallback queue,
  // which alternates buffers on consecutive captures).
  capturer->CaptureFrame();
  ASSERT_TRUE(frame0);
  const uint8_t* const shm_data = frame0->data();
  frame0.reset();

  capturer->CaptureFrame();
  ASSERT_TRUE(frame1);
  EXPECT_EQ(frame1->data(), shm_data);

  // Keeping frame1 alive must prevent overwriting its SHM backing buffer.
  capturer->CaptureFrame();
  ASSERT_TRUE(frame2);
  EXPECT_NE(frame2->data(), shm_data);
  EXPECT_TRUE(frame1->size().equals(frame2->size()));

  // Once frame1 is released, zero-copy resumes with the same SHM buffer.
  frame1.reset();
  frame2.reset();
  capturer->CaptureFrame();
  ASSERT_TRUE(frame3);
  EXPECT_EQ(frame3->data(), shm_data);
}

TEST(ScreenCapturerX11ZeroCopyTest, DisabledWhenDetectUpdatedRegionEnabled) {
  if (DesktopCapturer::IsRunningUnderWayland()) {
    GTEST_SKIP() << "X11 screen capturer is not used under Wayland.";
  }
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  if (!options.x_display()) {
    GTEST_SKIP() << "X11 display is not available.";
  }
  options.set_x11_zero_copy_shm(true);
  options.set_detect_updated_region(true);

  // Create the raw capturer directly so DesktopCapturerDifferWrapper does not
  // hold the previous frame, letting us check ScreenCapturerX11's own gate.
  class RawScreenCapturerHelper : public DesktopCapturer {
   public:
    static std::unique_ptr<DesktopCapturer> Create(
        const DesktopCaptureOptions& opts) {
      return DesktopCapturer::CreateRawScreenCapturer(opts);
    }
  };
  std::unique_ptr<DesktopCapturer> capturer =
      RawScreenCapturerHelper::Create(options);
  ASSERT_TRUE(capturer);

  MockDesktopCapturerCallback callback;
  std::unique_ptr<DesktopFrame> frame1;
  std::unique_ptr<DesktopFrame> frame2;
  EXPECT_CALL(callback, OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce(SaveUniquePtrArg(&frame1))
      .WillOnce(SaveUniquePtrArg(&frame2));

  capturer->Start(&callback);
  capturer->CaptureFrame();
  ASSERT_TRUE(frame1);
  const uint8_t* const first_data = frame1->data();
  frame1.reset();

  capturer->CaptureFrame();
  ASSERT_TRUE(frame2);
  EXPECT_NE(frame2->data(), first_data);
}

TEST(ScreenCapturerX11ZeroCopyTest,
     LatchesOffZeroCopyAfterRepeatedHeldFrameFallbacks) {
  if (DesktopCapturer::IsRunningUnderWayland()) {
    GTEST_SKIP() << "X11 screen capturer is not used under Wayland.";
  }
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  if (!options.x_display()) {
    GTEST_SKIP() << "X11 display is not available.";
  }
  options.set_x11_zero_copy_shm(true);

  std::unique_ptr<DesktopCapturer> capturer =
      DesktopCapturer::CreateScreenCapturer(options);
  ASSERT_TRUE(capturer);

  MockDesktopCapturerCallback callback;
  std::unique_ptr<DesktopFrame> current_frame;
  EXPECT_CALL(callback, OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillRepeatedly(SaveUniquePtrArg(&current_frame));

  capturer->Start(&callback);

  // Confirm zero-copy engages initially.
  capturer->CaptureFrame();
  ASSERT_TRUE(current_frame);
  const uint8_t* const shm_data = current_frame->data();
  current_frame.reset();

  capturer->CaptureFrame();
  ASSERT_TRUE(current_frame);
  ASSERT_EQ(current_frame->data(), shm_data);

  // Simulate a 1-frame-in-flight caller triggering 3 held-frame fallbacks.
  for (int i = 0; i < 3; ++i) {
    std::unique_ptr<DesktopFrame> held = std::move(current_frame);
    ASSERT_EQ(held->data(), shm_data);
    capturer->CaptureFrame();
    ASSERT_TRUE(current_frame);
    EXPECT_NE(current_frame->data(), shm_data);
    held.reset();
    current_frame.reset();
    if (i < 2) {
      capturer->CaptureFrame();
      ASSERT_TRUE(current_frame);
      EXPECT_EQ(current_frame->data(), shm_data);
    }
  }

  // Zero-copy should now stay latched off even with no held frames, so
  // consecutive captures alternate across the 2-slot fallback queue.
  capturer->CaptureFrame();
  ASSERT_TRUE(current_frame);
  const uint8_t* const queue_data1 = current_frame->data();
  current_frame.reset();

  capturer->CaptureFrame();
  ASSERT_TRUE(current_frame);
  const uint8_t* const queue_data2 = current_frame->data();
  current_frame.reset();

  EXPECT_NE(queue_data1, shm_data);
  EXPECT_NE(queue_data2, shm_data);
  EXPECT_NE(queue_data1, queue_data2);
}

TEST(ScreenCapturerX11ZeroCopyTest,
     ResetsQueueOnZeroCopyBeforeSubsequentFallback) {
  if (DesktopCapturer::IsRunningUnderWayland()) {
    GTEST_SKIP() << "X11 screen capturer is not used under Wayland.";
  }
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  if (!options.x_display()) {
    GTEST_SKIP() << "X11 display is not available.";
  }
  options.set_x11_zero_copy_shm(true);
  options.set_use_update_notifications(true);

  std::unique_ptr<DesktopCapturer> capturer =
      DesktopCapturer::CreateScreenCapturer(options);
  ASSERT_TRUE(capturer);

  MockDesktopCapturerCallback callback;
  std::unique_ptr<DesktopFrame> frame1;
  std::unique_ptr<DesktopFrame> frame2;
  std::unique_ptr<DesktopFrame> frame3;
  std::unique_ptr<DesktopFrame> frame4;
  EXPECT_CALL(callback, OnCaptureResultPtr(DesktopCapturer::Result::SUCCESS, _))
      .WillOnce(SaveUniquePtrArg(&frame1))
      .WillOnce(SaveUniquePtrArg(&frame2))
      .WillOnce(SaveUniquePtrArg(&frame3))
      .WillOnce(SaveUniquePtrArg(&frame4));

  capturer->Start(&callback);
  // Zero-copy capture.
  capturer->CaptureFrame();
  ASSERT_TRUE(frame1);

  // Fallback capture while frame1 is held populates the frame queue.
  capturer->CaptureFrame();
  ASSERT_TRUE(frame2);

  // Releasing both frames lets zero-copy resume and must reset the frame queue.
  frame1.reset();
  frame2.reset();
  capturer->CaptureFrame();
  ASSERT_TRUE(frame3);

  // Falling back again while frame3 is held must perform a full-screen refresh
  // rather than incrementally updating a stale queued buffer.
  capturer->CaptureFrame();
  ASSERT_TRUE(frame4);
  EXPECT_TRUE(frame4->updated_region().Equals(
      DesktopRegion(DesktopRect::MakeSize(frame4->size()))));
}

#endif  // defined(WEBRTC_USE_X11)

}  // namespace webrtc
