/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include <algorithm>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "api/audio_options.h"
#include "api/jsep.h"
#include "api/make_ref_counted.h"
#include "api/media_types.h"
#include "api/peer_connection_interface.h"
#include "api/rtp_parameters.h"
#include "api/rtp_transceiver_interface.h"
#include "api/scoped_refptr.h"
#include "api/sequence_checker.h"
#include "api/stats/rtc_stats_report.h"
#include "api/stats/rtcstats_objects.h"
#include "api/test/network_emulation/network_emulation_interfaces.h"
#include "api/units/time_delta.h"
#include "media/base/codec.h"
#include "media/base/media_constants.h"
#include "media/base/stream_params.h"
#include "modules/rtp_rtcp/source/rtp_util.h"
#include "pc/session_description.h"
#include "pc/test/mock_peer_connection_observers.h"
#include "rtc_base/checks.h"
#include "rtc_base/copy_on_write_buffer.h"
#include "test/gmock.h"
#include "test/gtest.h"
#include "test/network/network_emulation.h"
#include "test/peer_scenario/peer_scenario.h"
#include "test/peer_scenario/peer_scenario_client.h"
#include "test/peer_scenario/signaling_route.h"

namespace webrtc {
namespace test {
namespace {

using ::testing::Ge;
using ::testing::Gt;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::TestWithParam;
using ::testing::Values;

// Identifies an RTP packet on a specific stream (SSRC + 16-bit sequence
// number). Assumes fewer than 65,536 packets are sent per SSRC.
struct PacketKey {
  uint32_t ssrc;
  uint16_t seq_num;

  auto operator<=>(const PacketKey&) const = default;
};

// Test helper that formats the first byte-level difference between an original
// RTP packet and its retransmission for failure diagnostics.
std::string DescribeMismatch(const PacketKey& key,
                             std::span<const uint8_t> orig,
                             std::span<const uint8_t> retrans) {
  std::string msg = absl::StrCat("SSRC=", key.ssrc, " seq=", key.seq_num,
                                 " orig_size=", orig.size(),
                                 " retrans_size=", retrans.size());
  auto [orig_it, retrans_it] =
      std::mismatch(orig.begin(), orig.end(), retrans.begin(), retrans.end());
  if (orig_it != orig.end() && retrans_it != retrans.end()) {
    absl::StrAppend(&msg, " first_diff_offset=", orig_it - orig.begin(),
                    " orig=0x", absl::Hex(*orig_it), " retrans=0x",
                    absl::Hex(*retrans_it));
  }
  return msg;
}

// Captures outgoing RTP packets on the emulated network link to verify that
// every same-SSRC retransmission is bit-identical to the originally sent
// packet. OnOutgoingPacket() runs on the network task queue; Verify() must be
// called after PeerScenario teardown stops that queue.
class PacketCaptureState {
 public:
  PacketCaptureState()
      : network_sequence_checker_(SequenceChecker::kDetached) {}

  void OnOutgoingPacket(const EmulatedIpPacket& packet) {
    RTC_DCHECK_RUN_ON(&network_sequence_checker_);
    if (!IsRtpPacket(packet.data)) {
      return;
    }
    PacketKey key{
        .ssrc = ParseRtpSsrc(packet.data),
        .seq_num = ParseRtpSequenceNumber(packet.data),
    };
    auto [it, inserted] = original_packets_.try_emplace(key, packet.data);
    if (inserted) {
      return;
    }
    ++total_retransmissions_;
    if (packet.data != it->second) {
      ++non_bit_exact_retransmissions_;
      if (first_mismatch_details_.empty()) {
        first_mismatch_details_ =
            DescribeMismatch(key, it->second, packet.data);
      }
    }
  }

  // Must only be called after PeerScenario (and its network task queue) has
  // been destroyed.
  uint64_t total_retransmissions() const { return total_retransmissions_; }

  void Verify() const {
    EXPECT_THAT(original_packets_.size(), Gt(100u));
    EXPECT_THAT(total_retransmissions_, Gt(0u));
    EXPECT_EQ(non_bit_exact_retransmissions_, 0)
        << non_bit_exact_retransmissions_ << " of " << total_retransmissions_
        << " retransmissions were not bit-identical. First mismatch: "
        << first_mismatch_details_;
  }

 private:
  SequenceChecker network_sequence_checker_;
  std::map<PacketKey, CopyOnWriteBuffer> original_packets_;
  uint64_t total_retransmissions_ = 0;
  int non_bit_exact_retransmissions_ = 0;
  std::string first_mismatch_details_;
};

scoped_refptr<const RTCStatsReport> GetStatsAndProcess(
    PeerScenario& s,
    PeerScenarioClient* client) {
  auto stats_collector = make_ref_counted<MockRTCStatsCollectorCallback>();
  client->pc()->GetStats(stats_collector.get());
  s.ProcessMessages(TimeDelta::Millis(0));
  RTC_CHECK(stats_collector->called());
  return stats_collector->report();
}

void ExpectNoRtxInDescription(const SessionDescription& desc,
                              MediaType expected_type) {
  bool found_expected_media = false;
  for (const ContentInfo& content : desc.contents()) {
    const MediaContentDescription* media_desc = content.media_description();
    ASSERT_NE(media_desc, nullptr);
    if (media_desc->type() == expected_type) {
      found_expected_media = true;
    }
    for (const Codec& codec : media_desc->codecs()) {
      EXPECT_FALSE(absl::EqualsIgnoreCase(codec.name, kRtxCodecName))
          << "Unexpected RTX codec negotiated: " << codec.name;
    }
    for (const StreamParams& stream : media_desc->streams()) {
      for (const SsrcGroup& group : stream.ssrc_groups) {
        EXPECT_NE(group.semantics, kFidSsrcGroupSemantics)
            << "Unexpected FID (RTX) ssrc-group negotiated.";
      }
    }
  }
  EXPECT_TRUE(found_expected_media);
}

void EnableAudioNackInOffer(SessionDescriptionInterface* offer) {
  for (ContentInfo& content : offer->description()->contents()) {
    MediaContentDescription* media_desc = content.media_description();
    if (media_desc == nullptr || media_desc->type() != MediaType::AUDIO) {
      continue;
    }
    std::vector<Codec> codecs = media_desc->codecs();
    for (Codec& codec : codecs) {
      if (absl::EqualsIgnoreCase(codec.name, kOpusCodecName)) {
        codec.AddFeedbackParam(
            FeedbackParam(kRtcpFbParamNack, kParamValueEmpty));
      }
    }
    media_desc->set_codecs(codecs);
  }
}

class SameSsrcRetransmissionTest : public TestWithParam<MediaType> {};

// Exercises same-SSRC retransmissions (with RTX disabled) over a lossy link
// and verifies full wire-level bit-exactness against the originally
// transmitted packets.
TEST_P(SameSsrcRetransmissionTest, RetransmittedPacketsAreBitIdentical) {
  MediaType media_type = GetParam();
  PacketCaptureState state;
  scoped_refptr<const RTCStatsReport> caller_stats;

  // Scope PeerScenario so its network task queue is destroyed before
  // state.Verify() reads captured state on the test thread.
  {
    PeerScenario s(*::testing::UnitTest::GetInstance()->current_test_info());

    PeerScenarioClient* caller = s.CreateClient(PeerScenarioClient::Config());
    PeerScenarioClient* callee = s.CreateClient(PeerScenarioClient::Config());

    // Chain a lossless capture node before the 2% loss node so the watcher sees
    // every original packet before the lossy link can drop it.
    EmulatedNetworkNode* capture_node = s.net()->NodeBuilder().Build().node;
    EmulatedNetworkNode* lossy_node = s.net()
                                          ->NodeBuilder()
                                          .capacity_Mbps(2)
                                          .delay_ms(25)
                                          .loss(0.02)
                                          .Build()
                                          .node;
    EmulatedNetworkNode* ret_node =
        s.net()->NodeBuilder().capacity_Mbps(2).delay_ms(25).Build().node;

    if (media_type == MediaType::AUDIO) {
      caller->CreateAudio("AUDIO", AudioOptions());
    } else {
      caller->CreateVideo("VIDEO", PeerScenarioClient::VideoSendTrackConfig());
    }

    // Disable RTX via SetCodecPreferences before offer creation.
    std::vector<scoped_refptr<RtpTransceiverInterface>> transceivers =
        caller->pc()->GetTransceivers();
    ASSERT_EQ(transceivers.size(), 1u);
    for (const scoped_refptr<RtpTransceiverInterface>& transceiver :
         transceivers) {
      RtpCapabilities capabilities =
          caller->factory()->GetRtpSenderCapabilities(
              transceiver->media_type());
      std::erase_if(capabilities.codecs, [](const RtpCodecCapability& codec) {
        return absl::EqualsIgnoreCase(codec.name, kRtxCodecName);
      });
      ASSERT_THAT(capabilities.codecs, Not(IsEmpty()));
      ASSERT_TRUE(transceiver->SetCodecPreferences(capabilities.codecs).ok());
    }

    capture_node->router()->SetWatcher(
        [&state](const EmulatedIpPacket& packet) {
          state.OnOutgoingPacket(packet);
        });

    // Set up routes and signaling manually (instead of SimpleConnection) so we
    // can add audio NACK to the offer via `modify_offer` (after
    // caller->SetLocalDescription and before callee->SetRemoteDescription),
    // enabling callee NACK sending while `voe::ChannelSend` unconditionally
    // stores sent packets in history. Use dedicated lossless nodes for
    // signaling so one-shot ICE packets are neither dropped by `lossy_node` nor
    // routed through `capture_node`'s watcher.
    s.net()->CreateRoute(caller->endpoint(), {capture_node, lossy_node},
                         callee->endpoint());
    s.net()->CreateRoute(callee->endpoint(), {ret_node}, caller->endpoint());
    SignalingRoute signaling = s.ConnectSignaling(
        /*send_sdp_via_network=*/false, caller, callee,
        {s.net()->NodeBuilder().Build().node},
        {s.net()->NodeBuilder().Build().node});
    signaling.StartIceSignaling();
    bool offer_exchange_done = false;
    signaling.NegotiateSdp(
        [media_type](SessionDescriptionInterface* offer) {
          if (media_type == MediaType::AUDIO) {
            EnableAudioNackInOffer(offer);
          }
        },
        [&offer_exchange_done](const SessionDescriptionInterface&) {
          offer_exchange_done = true;
        });
    ASSERT_TRUE(s.net()->time_controller()->Wait(
        [&offer_exchange_done] { return offer_exchange_done; },
        TimeDelta::Seconds(5)));

    ASSERT_NE(caller->pc()->local_description(), nullptr);
    ASSERT_NE(caller->pc()->remote_description(), nullptr);
    ExpectNoRtxInDescription(*caller->pc()->local_description()->description(),
                             media_type);
    ExpectNoRtxInDescription(*caller->pc()->remote_description()->description(),
                             media_type);

    s.ProcessMessages(TimeDelta::Seconds(20));

    caller_stats = GetStatsAndProcess(s, caller);

    caller->pc()->Close();
    callee->pc()->Close();
  }

  ASSERT_NE(caller_stats, nullptr);
  std::vector<const RTCOutboundRtpStreamStats*> outbound_stats =
      caller_stats->GetStatsOfType<RTCOutboundRtpStreamStats>();
  // Only one outbound RTP stream (single m= section) is negotiated per test.
  ASSERT_EQ(outbound_stats.size(), 1u);
  EXPECT_THAT(outbound_stats[0]->nack_count, Optional(Gt(0u)));
  ASSERT_THAT(outbound_stats[0]->retransmitted_packets_sent, Optional(Gt(0u)));
  EXPECT_THAT(state.total_retransmissions(),
              Ge(*outbound_stats[0]->retransmitted_packets_sent));
  state.Verify();
}

INSTANTIATE_TEST_SUITE_P(All,
                         SameSsrcRetransmissionTest,
                         Values(MediaType::AUDIO, MediaType::VIDEO),
                         [](const testing::TestParamInfo<MediaType>& info) {
                           return info.param == MediaType::AUDIO ? "Audio"
                                                                 : "Video";
                         });

}  // namespace
}  // namespace test
}  // namespace webrtc
