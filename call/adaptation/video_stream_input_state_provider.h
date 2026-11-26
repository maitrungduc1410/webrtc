/*
 *  Copyright 2020 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef CALL_ADAPTATION_VIDEO_STREAM_INPUT_STATE_PROVIDER_H_
#define CALL_ADAPTATION_VIDEO_STREAM_INPUT_STATE_PROVIDER_H_

#include <optional>

#include "call/adaptation/encoder_settings.h"
#include "call/adaptation/video_stream_input_state.h"
#include "rtc_base/rate_tracker.h"
#include "rtc_base/synchronization/mutex.h"
#include "rtc_base/thread_annotations.h"
#include "system_wrappers/include/clock.h"

namespace webrtc {

class VideoStreamInputStateProvider {
 public:
  explicit VideoStreamInputStateProvider(Clock* clock);
  virtual ~VideoStreamInputStateProvider();

  void OnHasInputChanged(bool has_input);
  void OnFrameSizeObserved(int frame_size_pixels);
  void OnIncomingFrame();
  void OnEncoderSettingsChanged(const EncoderSettings& encoder_settings);

  // Overrides the tracked input frame rate for testing. Pass std::nullopt to
  // resume using the tracked rate.
  void SetInputFrameRateForTesting(std::optional<int> fps);

  virtual VideoStreamInputState InputState();

 private:
  Clock* const clock_;
  Mutex mutex_;
  RateTracker input_frame_rate_tracker_ RTC_GUARDED_BY(mutex_);
  std::optional<int> input_frame_rate_override_for_testing_
      RTC_GUARDED_BY(mutex_);
  VideoStreamInputState input_state_ RTC_GUARDED_BY(mutex_);
};

}  // namespace webrtc

#endif  // CALL_ADAPTATION_VIDEO_STREAM_INPUT_STATE_PROVIDER_H_
