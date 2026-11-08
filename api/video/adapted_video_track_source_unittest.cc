/*
 *  Copyright 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "api/video/adapted_video_track_source.h"

#include <optional>

#include "api/make_ref_counted.h"
#include "api/media_stream_interface.h"
#include "api/scoped_refptr.h"
#include "api/video/nv12_buffer.h"
#include "api/video/video_frame.h"
#include "api/video/video_frame_buffer.h"
#include "api/video/video_rotation.h"
#include "api/video/video_sink_interface.h"
#include "api/video/video_source_interface.h"
#include "test/gmock.h"
#include "test/gtest.h"

namespace webrtc {
namespace {

using ::testing::AllOf;
using ::testing::Property;

class TestSource : public AdaptedVideoTrackSource {
 public:
  using AdaptedVideoTrackSource::OnFrame;

  SourceState state() const override { return kLive; }
  bool remote() const override { return false; }
  bool is_screencast() const override { return false; }
  std::optional<bool> needs_denoising() const override { return false; }
};

class UnmappableBuffer : public VideoFrameBuffer {
 public:
  Type type() const override { return Type::kNative; }
  int width() const override { return 640; }
  int height() const override { return 480; }
  scoped_refptr<I420BufferInterface> ToI420() override { return nullptr; }
};

class MockSink : public VideoSinkInterface<VideoFrame> {
 public:
  MOCK_METHOD(void, OnFrame, (const VideoFrame&), (override));
  MOCK_METHOD(void, OnDiscardedFrame, (), (override));
};

VideoFrame CreateFrame(scoped_refptr<VideoFrameBuffer> buffer,
                       VideoRotation rotation) {
  return VideoFrame::Builder()
      .set_video_frame_buffer(buffer)
      .set_rotation(rotation)
      .set_timestamp_us(0)
      .build();
}

TEST(AdaptedVideoTrackSourceTest, RotatesNonI420FrameWhenRotationApplied) {
  auto source = make_ref_counted<TestSource>();
  MockSink sink;
  VideoSinkWants wants;
  wants.rotation_applied = true;
  static_cast<VideoSourceInterface<VideoFrame>*>(source.get())
      ->AddOrUpdateSink(&sink, wants);

  EXPECT_CALL(
      sink, OnFrame(AllOf(Property(&VideoFrame::width, 480),
                          Property(&VideoFrame::height, 640),
                          Property(&VideoFrame::rotation, kVideoRotation_0))));
  source->OnFrame(CreateFrame(NV12Buffer::Create(640, 480), kVideoRotation_90));
}

TEST(AdaptedVideoTrackSourceTest, KeepsRotationWhenRotationNotApplied) {
  auto source = make_ref_counted<TestSource>();
  MockSink sink;
  static_cast<VideoSourceInterface<VideoFrame>*>(source.get())
      ->AddOrUpdateSink(&sink, VideoSinkWants());

  EXPECT_CALL(
      sink, OnFrame(AllOf(Property(&VideoFrame::width, 640),
                          Property(&VideoFrame::height, 480),
                          Property(&VideoFrame::rotation, kVideoRotation_90))));
  source->OnFrame(CreateFrame(NV12Buffer::Create(640, 480), kVideoRotation_90));
}

TEST(AdaptedVideoTrackSourceTest, DropsFrameThatCannotBeConverted) {
  auto source = make_ref_counted<TestSource>();
  MockSink sink;
  VideoSinkWants wants;
  wants.rotation_applied = true;
  static_cast<VideoSourceInterface<VideoFrame>*>(source.get())
      ->AddOrUpdateSink(&sink, wants);

  EXPECT_CALL(sink, OnFrame).Times(0);
  EXPECT_CALL(sink, OnDiscardedFrame);
  source->OnFrame(
      CreateFrame(make_ref_counted<UnmappableBuffer>(), kVideoRotation_90));
}

}  // namespace
}  // namespace webrtc
