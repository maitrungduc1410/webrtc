/*
 *  Copyright (c) 2017 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "modules/desktop_capture/win/screen_capture_utils.h"

#include <optional>
#include <string>
#include <vector>

#include "modules/desktop_capture/desktop_capture_types.h"
#include "modules/desktop_capture/desktop_capturer.h"
#include "rtc_base/logging.h"
#include "test/gtest.h"

namespace webrtc {

TEST(ScreenCaptureUtilsTest, GetScreenList) {
  DesktopCapturer::SourceList screens;
  std::vector<std::string> device_names;

  ASSERT_TRUE(GetScreenList(&screens));
  screens.clear();
  ASSERT_TRUE(GetScreenList(&screens, &device_names));

  ASSERT_EQ(screens.size(), device_names.size());
}

TEST(ScreenCaptureUtilsTest, DeviceIndexToHmonitor) {
  DesktopCapturer::SourceList screens;
  ASSERT_TRUE(GetScreenList(&screens));
  if (screens.empty()) {
    RTC_LOG(LS_INFO)
        << "Skip ScreenCaptureUtilsTest on systems with no monitors.";
    GTEST_SKIP();
  }

  HMONITOR hmonitor;
  ASSERT_TRUE(GetHmonitorFromDeviceIndex(screens[0].id, &hmonitor));
  ASSERT_TRUE(IsMonitorValid(hmonitor));
}

TEST(ScreenCaptureUtilsTest, FullScreenDeviceIndexToHmonitor) {
  if (!HasActiveDisplay()) {
    RTC_LOG(LS_INFO)
        << "Skip ScreenCaptureUtilsTest on systems with no monitors.";
    GTEST_SKIP();
  }

  HMONITOR hmonitor;
  ASSERT_TRUE(GetHmonitorFromDeviceIndex(kFullDesktopScreenId, &hmonitor));
  ASSERT_EQ(hmonitor, static_cast<HMONITOR>(0));
  ASSERT_TRUE(IsMonitorValid(hmonitor));
}

TEST(ScreenCaptureUtilsTest, NoMonitors) {
  if (HasActiveDisplay()) {
    RTC_LOG(LS_INFO) << "Skip ScreenCaptureUtilsTest designed specifically for "
                        "systems with no monitors";
    GTEST_SKIP();
  }

  HMONITOR hmonitor;
  ASSERT_TRUE(GetHmonitorFromDeviceIndex(kFullDesktopScreenId, &hmonitor));
  ASSERT_EQ(hmonitor, static_cast<HMONITOR>(0));

  // The monitor should be invalid since the system has no attached displays.
  ASSERT_FALSE(IsMonitorValid(hmonitor));
}

// A capturer selects kInvalidScreenId to capture nothing.
TEST(ScreenCaptureUtilsTest, InvalidScreenIdHasEmptyRect) {
  EXPECT_TRUE(GetScreenRect(kInvalidScreenId, std::nullopt).is_empty());
}

TEST(ScreenCaptureUtilsTest, InvalidDeviceIndexToHmonitor) {
  HMONITOR hmonitor;
  ASSERT_FALSE(GetHmonitorFromDeviceIndex(kInvalidScreenId, &hmonitor));
}

TEST(ScreenCaptureUtilsTest, EveryScreenHasAnIdentity) {
  DesktopCapturer::SourceList screens;
  ASSERT_TRUE(GetScreenList(&screens));

  for (const DesktopCapturer::Source& screen : screens) {
    const std::optional<ScreenIdentity> identity = GetScreenIdentity(screen.id);
    ASSERT_TRUE(identity.has_value()) << screen.id;
    EXPECT_FALSE(identity->device_name.empty()) << screen.id;
    // The identity stays the same for as long as the display configuration
    // does.
    EXPECT_TRUE(GetScreenIdentity(screen.id) == identity) << screen.id;
  }
}

TEST(ScreenCaptureUtilsTest, NoIdentityWithoutAScreen) {
  EXPECT_FALSE(GetScreenIdentity(kFullDesktopScreenId).has_value());
  EXPECT_FALSE(GetScreenIdentity(kInvalidScreenId).has_value());
  // No system has this many display devices.
  EXPECT_FALSE(GetScreenIdentity(1000000).has_value());
}

TEST(ScreenCaptureUtilsTest, IdentityDiffersWithMonitorsAndScreenCount) {
  ScreenIdentity identity;
  identity.device_name = L"\\\\.\\DISPLAY1";
  identity.monitor_ids = {L"monitor A"};
  identity.screen_count = 2;

  ScreenIdentity same = identity;
  EXPECT_TRUE(same == identity);

  // The output shows another monitor.
  ScreenIdentity other_monitor = identity;
  other_monitor.monitor_ids = {L"monitor B"};
  EXPECT_FALSE(other_monitor == identity);

  // The output shows no monitor.
  ScreenIdentity no_monitor = identity;
  no_monitor.monitor_ids.clear();
  EXPECT_FALSE(no_monitor == identity);

  // A display was added or removed.
  ScreenIdentity other_count = identity;
  other_count.screen_count = 1;
  EXPECT_FALSE(other_count == identity);
}

}  // namespace webrtc
