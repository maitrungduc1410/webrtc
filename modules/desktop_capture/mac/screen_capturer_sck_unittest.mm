/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "modules/desktop_capture/mac/screen_capturer_sck.h"

#import <AppKit/AppKit.h>
#include <ApplicationServices/ApplicationServices.h>
#include <CoreFoundation/CoreFoundation.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <utility>

#include "modules/desktop_capture/desktop_capture_options.h"
#include "modules/desktop_capture/desktop_capturer.h"
#include "modules/desktop_capture/desktop_frame.h"
#include "modules/desktop_capture/desktop_geometry.h"
#include "test/gtest.h"

namespace webrtc {
namespace {

constexpr auto kCaptureTimeout = std::chrono::seconds(5);

struct RgbSample {
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
};

struct ScopedWindowCloser {
  NSWindow* __strong window;
  ~ScopedWindowCloser() { [window close]; }
};

template <typename Fn>
class LambdaCaptureCallback final : public DesktopCapturer::Callback {
 public:
  explicit LambdaCaptureCallback(Fn fn) : fn_(std::move(fn)) {}

  void OnCaptureResult(DesktopCapturer::Result result,
                       std::unique_ptr<DesktopFrame> frame) override {
    fn_(result, std::move(frame));
  }

 private:
  Fn fn_;
};

template <typename Fn>
LambdaCaptureCallback(Fn) -> LambdaCaptureCallback<Fn>;

RgbSample ReadCenterPixel(const DesktopFrame& frame) {
  const DesktopVector center(frame.size().width() / 2,
                             frame.size().height() / 2);
  const uint8_t* bgra = frame.GetFrameDataAtPos(center);
  return {.r = bgra[2], .g = bgra[1], .b = bgra[0]};
}

bool IsMagenta(const RgbSample& p) {
  return p.r > 210 && p.g < 45 && p.b > 210;
}

bool IsGreen(const RgbSample& p) {
  return p.r < 45 && p.g > 210 && p.b < 45;
}

// Captures a single frame on the current thread, optionally pumping the main
// CoreFoundation run loop while waiting.
DesktopCapturer::Result CaptureOneFrame(
    DesktopCapturer* capturer,
    std::unique_ptr<DesktopFrame>* out_frame,
    bool pump_main_run_loop) {
  DesktopCapturer::Result final_result =
      DesktopCapturer::Result::ERROR_TEMPORARY;
  LambdaCaptureCallback callback(
      [&](DesktopCapturer::Result result, std::unique_ptr<DesktopFrame> frame) {
        final_result = result;
        if (result == DesktopCapturer::Result::SUCCESS && frame) {
          *out_frame = std::move(frame);
        }
      });

  capturer->Start(&callback);
  const auto deadline = std::chrono::steady_clock::now() + kCaptureTimeout;
  while (final_result == DesktopCapturer::Result::ERROR_TEMPORARY &&
         std::chrono::steady_clock::now() < deadline) {
    capturer->CaptureFrame();
    if (final_result != DesktopCapturer::Result::ERROR_TEMPORARY) {
      break;
    }
    if (pump_main_run_loop) {
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.005, false);
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  return final_result;
}

class ScreenCapturerSckExclusionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!ScreenCapturerSckAvailable()) {
      GTEST_SKIP() << "ScreenCapturerSck requires macOS 14.0+";
    }
  }
};

TEST_F(ScreenCapturerSckExclusionTest,
       ReturnsNullptrWhenCombinedWithSystemPicker) {
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  options.set_allow_sck_capturer(true);
  options.set_allow_sck_system_picker(true);
  options.set_exclude_current_process_windows(true);

  EXPECT_EQ(CreateScreenCapturerSck(options), nullptr);
  EXPECT_EQ(DesktopCapturer::CreateScreenCapturer(options), nullptr);
  EXPECT_EQ(DesktopCapturer::CreateGenericCapturer(options), nullptr);
}

TEST_F(ScreenCapturerSckExclusionTest,
       DoesNotFallBackToScreenCapturerMacWhenExcludingSelf) {
  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  options.set_allow_sck_capturer(false);
  options.set_exclude_current_process_windows(true);

  EXPECT_EQ(DesktopCapturer::CreateScreenCapturer(options), nullptr);
}

TEST_F(ScreenCapturerSckExclusionTest, FailsClosedWhenProcessHasNoWindows) {
  if (!CGPreflightScreenCaptureAccess()) {
    GTEST_SKIP()
        << "ScreenCapturerSckExclusionTest needs TCC ScreenCapture access";
  }
  if (NSApp != nil) {
    GTEST_SKIP()
        << "NSApp was already initialized by an earlier test in this process";
  }

  DesktopCaptureOptions options = DesktopCaptureOptions::CreateDefault();
  options.set_allow_sck_capturer(true);
  options.set_exclude_current_process_windows(true);

  std::unique_ptr<DesktopCapturer> capturer = CreateScreenCapturerSck(options);
  ASSERT_NE(capturer, nullptr);
  capturer->SelectSource(CGMainDisplayID());

  std::unique_ptr<DesktopFrame> frame;
  EXPECT_EQ(CaptureOneFrame(capturer.get(),
                            &frame,
                            /*pump_main_run_loop=*/true),
            DesktopCapturer::Result::ERROR_PERMANENT);
  EXPECT_EQ(frame, nullptr);
}

TEST_F(ScreenCapturerSckExclusionTest,
       ExcludesCurrentProcessWindowFromCapturedFrame) {
  if (!CGPreflightScreenCaptureAccess()) {
    GTEST_SKIP()
        << "ScreenCapturerSckExclusionTest needs TCC ScreenCapture access";
  }

  @autoreleasepool {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    NSScreen* primary_screen = NSScreen.screens.firstObject;
    ASSERT_NE(primary_screen, nil);

    // Sample the baseline center pixel before creating the overlay window so
    // we choose a sentinel color guaranteed to differ from the background.
    DesktopCaptureOptions unfiltered_options =
        DesktopCaptureOptions::CreateDefault();
    unfiltered_options.set_allow_sck_capturer(true);
    unfiltered_options.set_detect_updated_region(false);
    unfiltered_options.set_exclude_current_process_windows(false);

    std::unique_ptr<DesktopFrame> baseline_frame;
    {
      std::unique_ptr<DesktopCapturer> baseline_capturer =
          CreateScreenCapturerSck(unfiltered_options);
      ASSERT_NE(baseline_capturer, nullptr);
      baseline_capturer->SelectSource(CGMainDisplayID());
      ASSERT_EQ(CaptureOneFrame(baseline_capturer.get(),
                                &baseline_frame,
                                /*pump_main_run_loop=*/true),
                DesktopCapturer::Result::SUCCESS);
      ASSERT_NE(baseline_frame, nullptr);
    }

    const bool use_magenta = !IsMagenta(ReadCenterPixel(*baseline_frame));
    NSColor* sentinel_color = use_magenta ?
        [NSColor colorWithSRGBRed:1.0 green:0.0 blue:1.0 alpha:1.0] :
        [NSColor colorWithSRGBRed:0.0 green:1.0 blue:0.0 alpha:1.0];
    auto matches_sentinel = [use_magenta](const RgbSample& sample) {
      return use_magenta ? IsMagenta(sample) : IsGreen(sample);
    };

    const NSRect screen_frame = primary_screen.frame;
    const NSRect window_rect = NSMakeRect(CGRectGetMidX(screen_frame) - 100.0,
                                          CGRectGetMidY(screen_frame) - 100.0,
                                          200.0,
                                          200.0);
    NSWindow* overlay_window =
        [[NSWindow alloc] initWithContentRect:window_rect
                                    styleMask:NSWindowStyleMaskBorderless
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    overlay_window.releasedWhenClosed = NO;
    ScopedWindowCloser overlay_closer{overlay_window};
    overlay_window.opaque = YES;
    overlay_window.backgroundColor = sentinel_color;
    overlay_window.level = NSScreenSaverWindowLevel;
    overlay_window.collectionBehavior =
        NSWindowCollectionBehaviorCanJoinAllSpaces |
        NSWindowCollectionBehaviorFullScreenAuxiliary |
        NSWindowCollectionBehaviorStationary;
    [overlay_window orderFrontRegardless];
    [overlay_window displayIfNeeded];

    // Phase 1: Verify an unfiltered ScreenCapturerSck stream observes the
    // current-process sentinel window at the center of the display.
    bool saw_sentinel_unfiltered = false;
    bool unfiltered_permanent_error = false;
    {
      std::unique_ptr<DesktopCapturer> unfiltered_capturer =
          CreateScreenCapturerSck(unfiltered_options);
      ASSERT_NE(unfiltered_capturer, nullptr);
      unfiltered_capturer->SelectSource(CGMainDisplayID());

      LambdaCaptureCallback callback([&](DesktopCapturer::Result result,
                                         std::unique_ptr<DesktopFrame> frame) {
        if (result == DesktopCapturer::Result::ERROR_PERMANENT) {
          unfiltered_permanent_error = true;
        } else if (result == DesktopCapturer::Result::SUCCESS && frame &&
                   matches_sentinel(ReadCenterPixel(*frame))) {
          saw_sentinel_unfiltered = true;
        }
      });

      unfiltered_capturer->Start(&callback);
      const auto deadline = std::chrono::steady_clock::now() + kCaptureTimeout;
      while (!saw_sentinel_unfiltered && !unfiltered_permanent_error &&
             std::chrono::steady_clock::now() < deadline) {
        unfiltered_capturer->CaptureFrame();
        if (saw_sentinel_unfiltered || unfiltered_permanent_error) {
          break;
        }
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
      }
    }
    ASSERT_FALSE(unfiltered_permanent_error);
    ASSERT_TRUE(saw_sentinel_unfiltered)
        << "Unfiltered ScreenCapturerSck did not observe sentinel window";

    // Phase 2: Verify an excluding capturer omits the current-process window.
    DesktopCaptureOptions excluded_options = unfiltered_options;
    excluded_options.set_exclude_current_process_windows(true);
    std::unique_ptr<DesktopCapturer> excluded_capturer =
        CreateScreenCapturerSck(excluded_options);
    ASSERT_NE(excluded_capturer, nullptr);
    excluded_capturer->SelectSource(CGMainDisplayID());

    std::unique_ptr<DesktopFrame> excluded_frame;
    ASSERT_EQ(CaptureOneFrame(excluded_capturer.get(),
                              &excluded_frame,
                              /*pump_main_run_loop=*/true),
              DesktopCapturer::Result::SUCCESS);
    ASSERT_NE(excluded_frame, nullptr);
    EXPECT_FALSE(matches_sentinel(ReadCenterPixel(*excluded_frame)));
  }
}

}  // namespace
}  // namespace webrtc
