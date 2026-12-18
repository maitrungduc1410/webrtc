/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "modules/video_capture/linux/pipewire_session.h"

#include <pipewire/pipewire.h>

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "api/make_ref_counted.h"
#include "api/scoped_refptr.h"
#include "common_video/libyuv/include/webrtc_libyuv.h"
#include "modules/video_capture/linux/device_info_pipewire.h"
#include "modules/video_capture/video_capture.h"
#include "modules/video_capture/video_capture_defines.h"
#include "rtc_base/synchronization/mutex.h"
#include "test/gtest.h"

namespace webrtc {
namespace videocapturemodule {

class PipeWireSessionTest : public ::testing::Test {
 protected:
  static VideoCaptureCapability MakeCapability() {
    VideoCaptureCapability cap;
    cap.width = 640;
    cap.height = 480;
    cap.maxFPS = 30;
    cap.videoType = VideoType::kNV12;
    return cap;
  }

  static void AddPendingNode(PipeWireSession& session,
                             uint32_t id,
                             std::string name,
                             std::vector<VideoCaptureCapability> caps) {
    PipeWireNode::PipeWireNodePtr node(
        new PipeWireNode(id, name, name, std::move(caps)));
    MutexLock lock(&session.nodes_lock_);
    session.pending_nodes_.push_back(std::move(node));
  }

  static void CompleteCoreSync(PipeWireSession& session) {
    PipeWireSession::OnCoreDone(&session, PW_ID_CORE, session.sync_seq_);
  }

  static void RemoveGlobal(PipeWireSession& session, uint32_t id) {
    PipeWireSession::OnRegistryGlobalRemove(&session, id);
  }

  static void LoseConnection(PipeWireSession& session) {
    session.OnConnectionLost();
  }
};

namespace {

class CallbackVideoInputFeedBack final : public VideoInputFeedBack {
 public:
  explicit CallbackVideoInputFeedBack(std::function<void()> on_change)
      : on_change_(std::move(on_change)) {}

  void OnDeviceChange() override { on_change_(); }

 private:
  std::function<void()> on_change_;
};

TEST_F(PipeWireSessionTest, NotifiesOnCameraAddAndRemoveWithoutDeadlock) {
  auto session = make_ref_counted<PipeWireSession>();
  DeviceInfoPipeWire device_info(session);

  std::vector<uint32_t> observed_counts;
  CallbackVideoInputFeedBack feedback([&] {
    // Calling NumberOfDevices() inside OnDeviceChange() verifies nodes_lock_
    // is released before notifying observers.
    observed_counts.push_back(device_info.NumberOfDevices());
  });
  device_info.RegisterVideoInputFeedBack(&feedback);

  // Initial enumeration should not fire OnDeviceChange().
  AddPendingNode(*session, /*id=*/10, "cam-1", {MakeCapability()});
  CompleteCoreSync(*session);
  EXPECT_EQ(device_info.NumberOfDevices(), 1u);
  EXPECT_TRUE(observed_counts.empty());

  // Hotplugging a camera with capabilities notifies observers.
  AddPendingNode(*session, /*id=*/20, "cam-2", {MakeCapability()});
  CompleteCoreSync(*session);
  ASSERT_EQ(observed_counts.size(), 1u);
  EXPECT_EQ(observed_counts[0], 2u);

  // Pending nodes without capabilities are not listed and do not notify.
  AddPendingNode(*session, /*id=*/30, "metadata-node", {});
  CompleteCoreSync(*session);
  EXPECT_EQ(device_info.NumberOfDevices(), 2u);
  EXPECT_EQ(observed_counts.size(), 1u);

  // Removing a non-camera global id does not notify.
  RemoveGlobal(*session, /*id=*/999);
  EXPECT_EQ(observed_counts.size(), 1u);

  // Removing a listed camera notifies observers without deadlocking.
  RemoveGlobal(*session, /*id=*/20);
  ASSERT_EQ(observed_counts.size(), 2u);
  EXPECT_EQ(observed_counts[1], 1u);

  device_info.DeRegisterVideoInputFeedBack(&feedback);
}

TEST_F(PipeWireSessionTest, NotifiesOnConnectionLostOnlyWhenCamerasWereListed) {
  {
    auto session = make_ref_counted<PipeWireSession>();
    DeviceInfoPipeWire device_info(session);

    int notifications = 0;
    uint32_t devices_during_callback = 99;
    bool connection_lost_during_callback = false;
    CallbackVideoInputFeedBack feedback([&] {
      ++notifications;
      devices_during_callback = device_info.NumberOfDevices();
      connection_lost_during_callback = session->connection_lost();
    });
    device_info.RegisterVideoInputFeedBack(&feedback);

    AddPendingNode(*session, /*id=*/10, "cam-1", {MakeCapability()});
    CompleteCoreSync(*session);
    ASSERT_EQ(notifications, 0);

    LoseConnection(*session);
    EXPECT_EQ(notifications, 1);
    EXPECT_EQ(devices_during_callback, 0u);
    EXPECT_TRUE(connection_lost_during_callback);

    device_info.DeRegisterVideoInputFeedBack(&feedback);
  }

  {
    auto session = make_ref_counted<PipeWireSession>();
    DeviceInfoPipeWire device_info(session);

    int notifications = 0;
    CallbackVideoInputFeedBack feedback([&] { ++notifications; });
    device_info.RegisterVideoInputFeedBack(&feedback);

    CompleteCoreSync(*session);
    LoseConnection(*session);
    EXPECT_EQ(notifications, 0);

    device_info.DeRegisterVideoInputFeedBack(&feedback);
  }
}

}  // namespace
}  // namespace videocapturemodule
}  // namespace webrtc
