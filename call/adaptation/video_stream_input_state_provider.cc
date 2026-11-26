/*
 *  Copyright 2020 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "call/adaptation/video_stream_input_state_provider.h"

#include <cmath>
#include <optional>

#include "call/adaptation/encoder_settings.h"
#include "call/adaptation/video_stream_adapter.h"
#include "call/adaptation/video_stream_input_state.h"
#include "rtc_base/checks.h"
#include "rtc_base/synchronization/mutex.h"
#include "system_wrappers/include/clock.h"

namespace webrtc {

VideoStreamInputStateProvider::VideoStreamInputStateProvider(Clock* clock)
    : clock_(clock), input_frame_rate_tracker_(100, 10u) {}

VideoStreamInputStateProvider::~VideoStreamInputStateProvider() {}

void VideoStreamInputStateProvider::OnHasInputChanged(bool has_input) {
  MutexLock lock(&mutex_);
  input_state_.set_has_input(has_input);
}

void VideoStreamInputStateProvider::OnFrameSizeObserved(int frame_size_pixels) {
  RTC_DCHECK_GT(frame_size_pixels, 0);
  MutexLock lock(&mutex_);
  input_state_.set_frame_size_pixels(frame_size_pixels);
}

void VideoStreamInputStateProvider::OnIncomingFrame() {
  MutexLock lock(&mutex_);
  if (clock_ != nullptr) {
    input_frame_rate_tracker_.Update(1, clock_->CurrentTime());
  }
}

void VideoStreamInputStateProvider::OnEncoderSettingsChanged(
    const EncoderSettings& encoder_settings) {
  MutexLock lock(&mutex_);
  input_state_.set_video_codec_type(
      encoder_settings.encoder_config().codec_type);
  input_state_.set_min_pixels_per_frame(
      encoder_settings.encoder_info().scaling_settings.min_pixels_per_frame);
  input_state_.set_single_active_stream_pixels(
      VideoStreamAdapter::GetSingleActiveLayerPixels(
          encoder_settings.video_codec()));
  input_state_.set_max_active_stream_pixels(
      encoder_settings.encoder_config().HasScaleResolutionDownTo()
          ? VideoStreamAdapter::GetMaxActiveLayerPixels(
                encoder_settings.video_codec())
          : std::nullopt);
}

void VideoStreamInputStateProvider::SetInputFrameRateForTesting(
    std::optional<int> fps) {
  MutexLock lock(&mutex_);
  input_frame_rate_override_for_testing_ = fps;
}

VideoStreamInputState VideoStreamInputStateProvider::InputState() {
  MutexLock lock(&mutex_);
  int input_fps = 0;
  if (input_frame_rate_override_for_testing_.has_value()) {
    input_fps = *input_frame_rate_override_for_testing_;
  } else if (clock_ != nullptr) {
    input_fps = static_cast<int>(
        std::round(input_frame_rate_tracker_.Rate(clock_->CurrentTime())));
  }
  input_state_.set_frames_per_second(input_fps);
  return input_state_;
}

}  // namespace webrtc
