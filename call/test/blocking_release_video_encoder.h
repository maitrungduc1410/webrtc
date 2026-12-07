/*
 *  Copyright 2026 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef CALL_TEST_BLOCKING_RELEASE_VIDEO_ENCODER_H_
#define CALL_TEST_BLOCKING_RELEASE_VIDEO_ENCODER_H_

#include <cstdint>
#include <utility>

#include "api/environment/environment.h"
#include "api/make_ref_counted.h"
#include "api/scoped_refptr.h"
#include "api/video/i420_buffer.h"
#include "api/video/video_frame.h"
#include "api/video/video_frame_buffer.h"
#include "api/video_codecs/video_codec.h"
#include "api/video_codecs/video_encoder.h"
#include "rtc_base/event.h"
#include "test/fake_vp8_encoder.h"

namespace webrtc {
namespace test {

class BlockingReleaseVideoEncoder : public FakeVp8Encoder {
 public:
  struct Events {
    Event* init_done = nullptr;
    Event* release_started = nullptr;
    Event* unblock_release = nullptr;
    Event* release_finished = nullptr;
    Event* destroyed = nullptr;
  };

  BlockingReleaseVideoEncoder(const Environment& env, Events events)
      : FakeVp8Encoder(env), events_(events) {}

  ~BlockingReleaseVideoEncoder() override {
    if (events_.destroyed != nullptr) {
      events_.destroyed->Set();
    }
  }

  int32_t InitEncode(const VideoCodec* config,
                     const Settings& settings) override {
    int32_t res = FakeVp8Encoder::InitEncode(config, settings);
    if (events_.init_done != nullptr) {
      events_.init_done->Set();
    }
    return res;
  }

  int32_t Release() override {
    if (events_.release_started != nullptr) {
      events_.release_started->Set();
    }
    if (events_.unblock_release != nullptr) {
      events_.unblock_release->Wait(Event::kForever);
    }
    int32_t res = FakeVp8Encoder::Release();
    if (events_.release_finished != nullptr) {
      events_.release_finished->Set();
    }
    return res;
  }

 private:
  Events events_;
};

inline VideoFrame CreateBlackVideoFrame(int width,
                                        int height,
                                        int64_t timestamp_ms) {
  scoped_refptr<I420Buffer> buffer = I420Buffer::Create(width, height);
  I420Buffer::SetBlack(buffer.get());
  return VideoFrame::Builder()
      .set_video_frame_buffer(buffer)
      .set_ntp_time_ms(timestamp_ms)
      .set_timestamp_ms(timestamp_ms)
      .build();
}

// Creates a black I420 VideoFrame whose buffer signals `on_destroyed` once the
// last reference to the frame buffer is dropped.
inline VideoFrame CreateBlackVideoFrameWithDestructionEvent(
    int width,
    int height,
    int64_t timestamp_ms,
    Event* on_destroyed) {
  class DestructionNotifyingI420Buffer : public I420BufferInterface {
   public:
    DestructionNotifyingI420Buffer(scoped_refptr<I420Buffer> inner,
                                   Event* on_destroyed)
        : inner_(std::move(inner)), on_destroyed_(on_destroyed) {}

    ~DestructionNotifyingI420Buffer() override {
      if (on_destroyed_ != nullptr) {
        on_destroyed_->Set();
      }
    }

    int width() const override { return inner_->width(); }
    int height() const override { return inner_->height(); }
    const uint8_t* DataY() const override { return inner_->DataY(); }
    const uint8_t* DataU() const override { return inner_->DataU(); }
    const uint8_t* DataV() const override { return inner_->DataV(); }
    int StrideY() const override { return inner_->StrideY(); }
    int StrideU() const override { return inner_->StrideU(); }
    int StrideV() const override { return inner_->StrideV(); }

   private:
    scoped_refptr<I420Buffer> inner_;
    Event* const on_destroyed_;
  };

  scoped_refptr<I420Buffer> buffer = I420Buffer::Create(width, height);
  I420Buffer::SetBlack(buffer.get());
  return VideoFrame::Builder()
      .set_video_frame_buffer(make_ref_counted<DestructionNotifyingI420Buffer>(
          std::move(buffer), on_destroyed))
      .set_ntp_time_ms(timestamp_ms)
      .set_timestamp_ms(timestamp_ms)
      .build();
}

}  // namespace test
}  // namespace webrtc

#endif  // CALL_TEST_BLOCKING_RELEASE_VIDEO_ENCODER_H_
