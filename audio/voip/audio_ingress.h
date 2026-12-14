/*
 *  Copyright (c) 2020 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef AUDIO_VOIP_AUDIO_INGRESS_H_
#define AUDIO_VOIP_AUDIO_INGRESS_H_

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>

#include "api/audio/audio_mixer.h"
#include "api/audio_codecs/audio_decoder_factory.h"
#include "api/audio_codecs/audio_format.h"
#include "api/environment/environment.h"
#include "api/neteq/neteq.h"
#include "api/scoped_refptr.h"
#include "api/sequence_checker.h"
#include "api/task_queue/task_queue_base.h"
#include "api/voip/voip_statistics.h"
#include "audio/audio_level.h"
#include "modules/audio_coding/acm2/acm_resampler.h"
#include "modules/rtp_rtcp/include/receive_statistics.h"
#include "modules/rtp_rtcp/include/remote_ntp_time_estimator.h"
#include "modules/rtp_rtcp/source/rtp_rtcp_interface.h"
#include "rtc_base/numerics/sequence_number_unwrapper.h"
#include "rtc_base/race_checker.h"
#include "rtc_base/synchronization/mutex.h"
#include "rtc_base/thread_annotations.h"

namespace webrtc {

// AudioIngress handles incoming RTP/RTCP packets from the remote
// media endpoint. Received RTP packets are injected into AcmReceiver and
// when audio output thread requests for audio samples to play through system
// output such as speaker device, AudioIngress provides the samples via its
// implementation on AudioMixer::Source interface.
//
// AudioIngress is created, used and destroyed on the network thread, the task
// queue that its owner (AudioChannel) and the RTP module are created on. The
// exceptions are the AudioMixer::Source methods GetAudioFrameWithInfo() and
// PreferredSampleRate(), which the audio mixer/playout thread calls, and the
// output audio level getters, which can be called on any thread.
//
// Note that this class is originally based on ChannelReceive in
// audio/channel_receive.cc with non-audio related logic trimmed as aimed for
// smaller footprint.
class AudioIngress : public AudioMixer::Source {
 public:
  AudioIngress(const Environment& env,
               RtpRtcpInterface* rtp_rtcp,
               ReceiveStatistics* receive_statistics,
               scoped_refptr<AudioDecoderFactory> decoder_factory);
  ~AudioIngress() override;

  // Start or stop receiving operation of AudioIngress.
  bool StartPlay();
  void StopPlay() {
    RTC_DCHECK_RUN_ON(network_thread_);
    playing_ = false;
    output_audio_level_.ResetLevelFullRange();
  }

  // Query the state of the AudioIngress.
  bool IsPlaying() const {
    RTC_DCHECK_RUN_ON(network_thread_);
    return playing_;
  }

  // Set the decoder formats and payload type for AcmReceiver where the
  // key type (int) of the map is the payload type of SdpAudioFormat.
  void SetReceiveCodecs(const std::map<int, SdpAudioFormat>& codecs);

  // APIs to handle received RTP/RTCP packets from caller.
  void ReceivedRTPPacket(std::span<const uint8_t> rtp_packet);
  void ReceivedRTCPPacket(std::span<const uint8_t> rtcp_packet);

  // See comments on LevelFullRange, TotalEnergy, TotalDuration from
  // audio/audio_level.h.
  int GetOutputAudioLevel() const {
    return output_audio_level_.LevelFullRange();
  }
  double GetOutputTotalEnergy() const {
    return output_audio_level_.TotalEnergy();
  }
  double GetOutputTotalDuration() const {
    return output_audio_level_.TotalDuration();
  }

  NetEqLifetimeStatistics GetNetEqLifetimeStatistics() const;

  ChannelStatistics GetChannelStatistics();

  // Implementation of AudioMixer::Source interface.
  AudioMixer::Source::AudioFrameInfo GetAudioFrameWithInfo(
      int sampling_rate,
      AudioFrame* audio_frame) override;
  int Ssrc() const override {
    RTC_DCHECK_RUN_ON(network_thread_);
    // Missing `remote_ssrc_` is converted to 0 for legacy reasons
    // (`AudioMixer::Source::Ssrc()` returns `int`).
    return static_cast<int>(remote_ssrc_.value_or(0));
  }
  int PreferredSampleRate() const override {
    MutexLock lock(&neteq_mutex_);
    std::optional<NetEq::DecoderFormat> decoder =
        neteq_->GetCurrentDecoderFormat();

    // If we haven't received any RTP packet from remote and thus
    // last_packet_sampling_rate is not available then use NetEq's sampling
    // rate as that would be what would be used for audio output sample.
    return std::max(decoder ? decoder->sample_rate_hz : 0,
                    neteq_->last_output_sample_rate_hz());
  }

 private:
  const Environment env_;

  // The network thread, which AudioIngress is created on. See class comment.
  TaskQueueBase* const network_thread_;

  // Indicates AudioIngress status as caller invokes Start/StopPlaying.
  // If not playing, incoming RTP data processing is skipped, thus
  // producing no data to output device.
  std::atomic<bool> playing_;

  // ReceiveStatistics is accessed on the network thread (and internally
  // synchronized for access from `rtp_rtcp_`).
  ReceiveStatistics* const rtp_receive_statistics_
      RTC_PT_GUARDED_BY(network_thread_);

  RtpRtcpInterface* const rtp_rtcp_ RTC_PT_GUARDED_BY(network_thread_);

  mutable Mutex neteq_mutex_;
  const std::unique_ptr<NetEq> neteq_ RTC_GUARDED_BY(neteq_mutex_);

  // Synchronization is handled internally by voe::AudioLevel.
  voe::AudioLevel output_audio_level_;

  // Currently active remote ssrc from remote media endpoint.
  std::optional<uint32_t> remote_ssrc_ RTC_GUARDED_BY(network_thread_);

  // For receiving RTP statistics, this tracks the sampling rate value
  // per payload type set when caller set via SetReceiveCodecs.
  std::map<int, int> receive_codec_info_ RTC_GUARDED_BY(network_thread_);

  mutable Mutex ntp_estimator_mutex_;
  RemoteNtpTimeEstimator ntp_estimator_ RTC_GUARDED_BY(ntp_estimator_mutex_);

  // The following members are only accessed on the playout thread in
  // GetAudioFrameWithInfo().
  RaceChecker audio_thread_race_checker_;
  // The first rtp timestamp of the output audio frame that is used to
  // calculate elapsed time for subsequent audio frames.
  int64_t first_rtp_timestamp_ RTC_GUARDED_BY(audio_thread_race_checker_);
  RtpTimestampUnwrapper timestamp_wrap_handler_
      RTC_GUARDED_BY(audio_thread_race_checker_);
  acm2::ResamplerHelper resampler_helper_
      RTC_GUARDED_BY(audio_thread_race_checker_);
};

NetEq::Config CreateNetEqConfigForTesting(const Environment& env);

}  // namespace webrtc

#endif  // AUDIO_VOIP_AUDIO_INGRESS_H_
