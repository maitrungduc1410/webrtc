/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include <atomic>
#include <memory>
#include <utility>
#include <vector>

#include "api/jsep.h"
#include "api/rtp_parameters.h"
#include "api/scoped_refptr.h"
#include "api/stats/rtc_stats_report.h"
#include "api/stats/rtcstats_objects.h"
#include "api/test/network_emulation_manager.h"
#include "api/units/data_rate.h"
#include "api/units/time_delta.h"
#include "media/base/codec.h"
#include "media/base/media_constants.h"
#include "media/engine/fake_video_codec_factory.h"
#include "pc/session_description.h"
#include "test/create_frame_generator_capturer.h"
#include "test/gtest.h"
#include "test/network/network_emulation.h"
#include "test/peer_scenario/bwe_integration_tests/stats_utilities.h"
#include "test/peer_scenario/peer_scenario.h"
#include "test/peer_scenario/peer_scenario_client.h"
#include "test/peer_scenario/signaling_route.h"

namespace webrtc {
namespace {

using test::GetAvailableSendBitrate;
using test::GetStatsAndProcess;
using test::PeerScenario;
using test::PeerScenarioClient;

struct OverheadAccountingResult {
  DataRate available_bwe = DataRate::Zero();
  DataRate video_target_bitrate = DataRate::Zero();
};

OverheadAccountingResult RunOverheadAccountingTest(
    PeerScenario& s,
    PeerScenarioClient::Config config,
    bool disable_send_side_bwe = false) {
  config.video.encoder_factory_builder = [] {
    return std::make_unique<FakeVideoEncoderFactory>();
  };
  config.video.decoder_factory_builder = [] {
    return std::make_unique<FakeVideoDecoderFactory>();
  };
  PeerScenarioClient* caller = s.CreateClient(config);
  PeerScenarioClient* callee = s.CreateClient(config);

  EmulatedNetworkNode* caller_to_callee =
      s.net()
          ->NodeBuilder()
          .capacity(DataRate::KilobitsPerSec(1000))
          .delay_ms(25)
          .Build()
          .node;
  EmulatedNetworkNode* callee_to_caller =
      s.net()
          ->NodeBuilder()
          .capacity(DataRate::KilobitsPerSec(1000))
          .delay_ms(25)
          .Build()
          .node;

  PeerScenarioClient::VideoSendTrackConfig video_conf;
  video_conf.generator.squares_video->framerate = 30;
  video_conf.generator.squares_video->width = 640;
  video_conf.generator.squares_video->height = 360;
  caller->CreateVideo("VIDEO", video_conf);

  if (disable_send_side_bwe) {
    s.net()->CreateRoute(caller->endpoint(), {caller_to_callee},
                         callee->endpoint());
    s.net()->CreateRoute(callee->endpoint(), {callee_to_caller},
                         caller->endpoint());
    auto signaling = s.ConnectSignaling(caller, callee, {caller_to_callee},
                                        {callee_to_caller});
    signaling.StartIceSignaling();
    std::atomic<bool> offer_exchange_done(false);
    signaling.NegotiateSdp(
        [](SessionDescriptionInterface* offer) {
          for (ContentInfo& content_info : offer->description()->contents()) {
            content_info.media_description()->set_rtcp_fb_ack_ccfb(false);
            std::vector<Codec> codecs =
                content_info.media_description()->codecs();
            for (Codec& codec : codecs) {
              codec.feedback_params.Remove(
                  FeedbackParam(kRtcpFbParamTransportCc));
            }
            content_info.media_description()->set_codecs(codecs);
            RtpHeaderExtensions filtered_extensions;
            for (const RtpExtension& extension :
                 content_info.media_description()->rtp_header_extensions()) {
              if (extension.uri != RtpExtension::kTransportSequenceNumberUri) {
                filtered_extensions.push_back(extension);
              }
            }
            content_info.media_description()->set_rtp_header_extensions(
                filtered_extensions);
          }
        },
        [&](const SessionDescriptionInterface& answer) {
          offer_exchange_done = true;
        });
    s.WaitAndProcess(&offer_exchange_done);
  } else {
    s.SimpleConnection(caller, callee, {caller_to_callee}, {callee_to_caller});
  }
  s.ProcessMessages(TimeDelta::Seconds(5));

  scoped_refptr<const RTCStatsReport> stats = GetStatsAndProcess(s, caller);
  OverheadAccountingResult result;
  result.available_bwe = GetAvailableSendBitrate(stats);
  auto outbound_rtp = stats->GetStatsOfType<RTCOutboundRtpStreamStats>();
  EXPECT_EQ(outbound_rtp.size(), 1u);
  if (!outbound_rtp.empty() && outbound_rtp[0]->target_bitrate.has_value()) {
    result.video_target_bitrate =
        DataRate::BitsPerSec(*outbound_rtp[0]->target_bitrate);
  }
  return result;
}

TEST(OverheadAccountingTest, CcfbWithScreamV2AccountsForPacketOverhead) {
  PeerScenario s(*testing::UnitTest::GetInstance()->current_test_info());
  PeerScenarioClient::Config config;
  config.field_trials.Set("WebRTC-RFC8888CongestionControlFeedback",
                          "Enabled,offer:true");
  config.field_trials.Set("WebRTC-Bwe-ScreamV2", "Enabled");

  OverheadAccountingResult result =
      RunOverheadAccountingTest(s, std::move(config));
  ASSERT_GT(result.available_bwe, DataRate::KilobitsPerSec(400));
  ASSERT_LT(result.available_bwe, DataRate::KilobitsPerSec(1500));
  // Packet overhead (RTP header + transport overhead) is ~4-6% at 1 Mbps, so
  // the video encoder target bitrate must leave headroom below the wire BWE.
  EXPECT_LT(result.video_target_bitrate, result.available_bwe * 0.96);
  EXPECT_GT(result.video_target_bitrate, result.available_bwe * 0.80);
}

TEST(OverheadAccountingTest, TwccWithGoogCcAccountsForPacketOverhead) {
  PeerScenario s(*testing::UnitTest::GetInstance()->current_test_info());
  PeerScenarioClient::Config config;

  OverheadAccountingResult result =
      RunOverheadAccountingTest(s, std::move(config));
  ASSERT_GT(result.available_bwe, DataRate::KilobitsPerSec(400));
  ASSERT_LT(result.available_bwe, DataRate::KilobitsPerSec(1500));
  EXPECT_LT(result.video_target_bitrate, result.available_bwe * 0.96);
  EXPECT_GT(result.video_target_bitrate, result.available_bwe * 0.80);
}

TEST(OverheadAccountingTest, TwccWithRfc8888DisabledAccountsForPacketOverhead) {
  PeerScenario s(*testing::UnitTest::GetInstance()->current_test_info());
  PeerScenarioClient::Config config;
  config.field_trials.Set("WebRTC-RFC8888CongestionControlFeedback",
                          "Disabled");

  OverheadAccountingResult result =
      RunOverheadAccountingTest(s, std::move(config));
  ASSERT_GT(result.available_bwe, DataRate::KilobitsPerSec(400));
  ASSERT_LT(result.available_bwe, DataRate::KilobitsPerSec(1500));
  EXPECT_LT(result.video_target_bitrate, result.available_bwe * 0.96);
  EXPECT_GT(result.video_target_bitrate, result.available_bwe * 0.80);
}

TEST(OverheadAccountingTest, ReceiveSideBweDoesNotSubtractPacketOverhead) {
  PeerScenario s(*testing::UnitTest::GetInstance()->current_test_info());
  PeerScenarioClient::Config config;

  OverheadAccountingResult result = RunOverheadAccountingTest(
      s, std::move(config), /*disable_send_side_bwe=*/true);
  ASSERT_GT(result.available_bwe, DataRate::KilobitsPerSec(400));
  ASSERT_LT(result.available_bwe, DataRate::KilobitsPerSec(1500));
  // REMB estimates payload rate without transport/RTP packet overhead, so
  // RtpVideoSender does not subtract packet overhead from the encoder target.
  EXPECT_GT(result.video_target_bitrate, result.available_bwe * 0.98);
  EXPECT_LE(result.video_target_bitrate, result.available_bwe);
}

}  // namespace
}  // namespace webrtc
