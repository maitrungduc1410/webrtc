/*
 *  Copyright (c) 2020 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "audio/voip/audio_channel.h"

#include <cstdint>
#include <memory>
#include <utility>

#include "api/audio/audio_mixer.h"
#include "api/audio_codecs/audio_decoder_factory.h"
#include "api/call/transport.h"
#include "api/environment/environment.h"
#include "api/rtp_headers.h"
#include "api/scoped_refptr.h"
#include "api/voip/voip_statistics.h"
#include "audio/voip/audio_egress.h"
#include "audio/voip/audio_ingress.h"
#include "modules/rtp_rtcp/include/receive_statistics.h"
#include "modules/rtp_rtcp/include/report_block_data.h"
#include "modules/rtp_rtcp/include/rtp_rtcp_defines.h"
#include "modules/rtp_rtcp/source/rtp_rtcp_impl2.h"
#include "modules/rtp_rtcp/source/rtp_rtcp_interface.h"
#include "rtc_base/checks.h"

namespace webrtc {

namespace {

constexpr int kRtcpReportIntervalMs = 5000;

std::unique_ptr<ModuleRtpRtcpImpl2> CreateRtpRtcpModule(
    const Environment& env,
    Transport* transport,
    uint32_t local_ssrc,
    ReceiveStatistics* receive_statistics,
    ReportBlockDataObserver* report_block_data_observer) {
  RtpRtcpInterface::Configuration rtp_config;
  rtp_config.audio = true;
  rtp_config.receive_statistics = receive_statistics;
  rtp_config.report_block_data_observer = report_block_data_observer;
  rtp_config.rtcp_report_interval_ms = kRtcpReportIntervalMs;
  rtp_config.outgoing_transport = transport;
  rtp_config.local_media_ssrc = local_ssrc;
  rtp_config.rtcp_mode = RtcpMode::kCompound;
  return ModuleRtpRtcpImpl2::CreateSendModule(env, rtp_config);
}

}  // namespace

AudioChannel::AudioChannel(const Environment& env,
                           Transport* transport,
                           uint32_t local_ssrc,
                           AudioMixer* audio_mixer,
                           scoped_refptr<AudioDecoderFactory> decoder_factory)
    : audio_mixer_(audio_mixer),
      receive_statistics_(ReceiveStatistics::Create(&env.clock())),
      rtp_rtcp_(CreateRtpRtcpModule(env,
                                    transport,
                                    local_ssrc,
                                    receive_statistics_.get(),
                                    this)),
      ingress_(env,
               rtp_rtcp_.get(),
               receive_statistics_.get(),
               std::move(decoder_factory)),
      egress_(env, rtp_rtcp_.get()) {
  RTC_DCHECK(audio_mixer);

  // Set the instance of audio ingress to be part of audio mixer for ADM to
  // fetch audio samples to play.
  audio_mixer_->AddSource(&ingress_);
}

AudioChannel::~AudioChannel() {
  if (egress_.IsSending()) {
    StopSend();
  }
  if (ingress_.IsPlaying()) {
    StopPlay();
  }

  audio_mixer_->RemoveSource(&ingress_);
}

bool AudioChannel::StartSend() {
  // If encoder has not been set, return false.
  if (!egress_.GetEncoderFormat()) {
    return false;
  }

  // Start sending with RTP stack if it has not been sending yet. This is done
  // before AudioEgress starts sending media, since the RTP stack drops frames
  // that are encoded while it isn't sending.
  if (!rtp_rtcp_->Sending()) {
    rtp_rtcp_->SetSendingStatus(true);
  }
  return egress_.StartSend();
}

void AudioChannel::StopSend() {
  egress_.StopSend();

  // Deactivate RTP stack when both sending and receiving are stopped.
  // SetSendingStatus(false) triggers the transmission of RTCP BYE
  // message to remote endpoint.
  if (!ingress_.IsPlaying() && rtp_rtcp_->Sending()) {
    rtp_rtcp_->SetSendingStatus(false);
  }
}

bool AudioChannel::StartPlay() {
  // If decoders have not been set, return false.
  if (!ingress_.StartPlay()) {
    return false;
  }

  // If RTP stack is not sending then start sending as in recv-only mode, RTCP
  // receiver report is expected.
  if (!rtp_rtcp_->Sending()) {
    rtp_rtcp_->SetSendingStatus(true);
  }
  return true;
}

void AudioChannel::StopPlay() {
  ingress_.StopPlay();

  // Deactivate RTP stack only when both sending and receiving are stopped.
  if (!egress_.IsSending() && rtp_rtcp_->Sending()) {
    rtp_rtcp_->SetSendingStatus(false);
  }
}

IngressStatistics AudioChannel::GetIngressStatistics() {
  IngressStatistics ingress_stats;
  ingress_stats.neteq_stats = ingress_.GetNetEqLifetimeStatistics();
  ingress_stats.total_duration = ingress_.GetOutputTotalDuration();
  return ingress_stats;
}

ChannelStatistics AudioChannel::GetChannelStatistics() {
  ChannelStatistics channel_stat = ingress_.GetChannelStatistics();

  StreamDataCounters rtp_stats, rtx_stats;
  rtp_rtcp_->GetSendStreamDataCounters(&rtp_stats, &rtx_stats);
  channel_stat.bytes_sent =
      rtp_stats.transmitted.payload_bytes + rtx_stats.transmitted.payload_bytes;
  channel_stat.packets_sent =
      rtp_stats.transmitted.packets + rtx_stats.transmitted.packets;

  return channel_stat;
}

void AudioChannel::OnReportBlockDataUpdated(ReportBlockData report_block) {
  egress_.OnReceivedUplinkPacketLossFraction(report_block.fraction_lost());
}

}  // namespace webrtc
