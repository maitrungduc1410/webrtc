/*
 *  Copyright (c) 2015 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "modules/congestion_controller/rtp/transport_feedback_adapter.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "api/transport/ecn_marking.h"
#include "api/transport/network_types.h"
#include "api/units/data_size.h"
#include "api/units/time_delta.h"
#include "api/units/timestamp.h"
#include "modules/rtp_rtcp/include/rtp_rtcp_defines.h"
#include "modules/rtp_rtcp/source/ntp_time_util.h"
#include "modules/rtp_rtcp/source/rtcp_packet/congestion_control_feedback.h"
#include "modules/rtp_rtcp/source/rtcp_packet/transport_feedback.h"
#include "modules/rtp_rtcp/source/rtp_packet_to_send.h"
#include "rtc_base/buffer.h"
#include "rtc_base/network/sent_packet.h"
#include "system_wrappers/include/clock.h"
#include "test/gmock.h"
#include "test/gtest.h"
#include "test/near_matcher.h"

namespace webrtc {
namespace {

using ::testing::AllOf;
using ::testing::Bool;
using ::testing::Contains;
using ::testing::Eq;
using ::testing::Field;
using ::testing::IsFalse;
using ::testing::NotNull;
using ::testing::Property;
using ::testing::SizeIs;
using ::testing::TestParamInfo;

const PacedPacketInfo kPacingInfo0(0, 5, 2000);

struct PacketTemplate {
  uint32_t ssrc = 1;
  int64_t transport_sequence_number = 0;
  uint16_t rtp_sequence_number = 2;
  RtpPacketMediaType media_type = RtpPacketMediaType::kVideo;
  DataSize packet_size = DataSize::Bytes(100);

  bool send_as_ect1 = true;
  EcnMarking ecn = EcnMarking::kNotEct;
  Timestamp send_timestamp = Timestamp::Millis(0);
  PacedPacketInfo pacing_info;
  Timestamp receive_timestamp = Timestamp::MinusInfinity();

  bool is_audio = false;
};

std::vector<PacketTemplate> CreatePacketTemplates(
    uint32_t number_of_ssrcs,
    uint32_t packets_per_ssrc,
    int64_t first_transport_sequence_number = 99) {
  int64_t transport_sequence_number = first_transport_sequence_number;
  Timestamp send_time = Timestamp::Millis(200);
  Timestamp receive_time = Timestamp::Millis(100);
  std::vector<PacketTemplate> packets;

  for (uint32_t ssrc = 3; ssrc < 3 + number_of_ssrcs; ++ssrc) {
    for (int rtp_sequence_number = ssrc * 10;
         rtp_sequence_number < static_cast<int>(ssrc * 10 + packets_per_ssrc);
         ++rtp_sequence_number) {
      packets.push_back({
          .ssrc = ssrc,
          .transport_sequence_number = transport_sequence_number++,
          .rtp_sequence_number = static_cast<uint16_t>(rtp_sequence_number),
          .send_timestamp = send_time,
          .pacing_info = kPacingInfo0,
          .receive_timestamp = receive_time,
      });
      send_time += TimeDelta::Millis(10);
      receive_time += TimeDelta::Millis(13);
    }
  }
  return packets;
}

void ComparePacketFeedbackVectors(const std::vector<PacketTemplate>& truth,
                                  const std::vector<PacketResult>& input) {
  ASSERT_EQ(truth.size(), input.size());
  size_t len = truth.size();
  // truth contains the input data for the test, and input is what will be
  // sent to the bandwidth estimator. truth.arrival_tims_ms is used to
  // populate the transport feedback messages. As these times may be changed
  // (because of resolution limits in the packets, and because of the time
  // base adjustment performed by the TransportFeedbackAdapter at the first
  // packet, the truth[x].arrival_time and input[x].arrival_time may not be
  // equal. However, the difference must be the same for all x.
  TimeDelta arrival_time_delta =
      truth[0].receive_timestamp - input[0].receive_time;
  for (size_t i = 0; i < len; ++i) {
    EXPECT_EQ(truth[i].receive_timestamp.IsFinite(), input[i].IsReceived());
    if (input[i].IsReceived()) {
      EXPECT_EQ(truth[i].receive_timestamp - input[i].receive_time,
                arrival_time_delta);
    }
    EXPECT_EQ(truth[i].send_timestamp, input[i].sent_packet.send_time);
    EXPECT_EQ(truth[i].transport_sequence_number,
              input[i].sent_packet.sequence_number);
    EXPECT_EQ(truth[i].packet_size, input[i].sent_packet.size);
    EXPECT_EQ(truth[i].pacing_info, input[i].sent_packet.pacing_info);
    EXPECT_EQ(truth[i].is_audio, input[i].sent_packet.audio);
    EXPECT_EQ(input[i].rtp_packet_info->rtp_sequence_number,
              truth[i].rtp_sequence_number);
    EXPECT_EQ(input[i].rtp_packet_info->ssrc, truth[i].ssrc);
    EXPECT_EQ(input[i].rtp_packet_info->is_retransmission,
              truth[i].media_type == RtpPacketMediaType::kRetransmission);
  }
}

RtpPacketToSend CreatePacketToSend(PacketTemplate packet) {
  RtpPacketToSend send_packet(nullptr);
  send_packet.SetSsrc(packet.ssrc);
  send_packet.SetPayloadSize(packet.packet_size.bytes() -
                             send_packet.headers_size());
  send_packet.SetSequenceNumber(packet.rtp_sequence_number);
  send_packet.set_transport_sequence_number(packet.transport_sequence_number);
  send_packet.set_packet_type(packet.is_audio ? RtpPacketMediaType::kAudio
                                              : RtpPacketMediaType::kVideo);
  if (packet.send_as_ect1) {
    send_packet.set_send_as_ect1();
  }

  return send_packet;
}

rtcp::TransportFeedback BuildRtcpTransportFeedbackPacket(
    std::span<const PacketTemplate> packets) {
  rtcp::TransportFeedback feedback;
  feedback.SetBase(packets[0].transport_sequence_number,
                   packets[0].receive_timestamp);

  for (const PacketTemplate& packet : packets) {
    if (packet.receive_timestamp.IsFinite()) {
      EXPECT_TRUE(feedback.AddReceivedPacket(packet.transport_sequence_number,
                                             packet.receive_timestamp));
    }
  }
  return feedback;
}

rtcp::CongestionControlFeedback BuildRtcpCongestionControlFeedbackPacket(
    std::span<const PacketTemplate> packets) {
  // Assume the feedback was sent when the last packet was received.
  Timestamp feedback_sent_time = Timestamp::MinusInfinity();
  for (auto it = packets.rbegin(); it != packets.rend(); ++it) {
    if (it->receive_timestamp.IsFinite()) {
      feedback_sent_time = it->receive_timestamp;
      break;
    }
  }

  std::vector<rtcp::CongestionControlFeedback::PacketInfo> packet_infos;
  for (const PacketTemplate& packet : packets) {
    rtcp::CongestionControlFeedback::PacketInfo packet_info = {
        .ssrc = packet.ssrc,
        .sequence_number = packet.rtp_sequence_number,
        .ecn = packet.ecn};
    if (packet.receive_timestamp.IsFinite()) {
      packet_info.arrival_time_offset =
          feedback_sent_time - packet.receive_timestamp;
    }
    packet_infos.push_back(packet_info);
  }

  SimulatedClock clock(feedback_sent_time);
  uint32_t compact_ntp =
      CompactNtp(clock.ConvertTimestampToNtpTime(feedback_sent_time));
  return rtcp::CongestionControlFeedback(std::move(packet_infos), compact_ntp);
}

Timestamp TimeNow() {
  return Timestamp::Millis(1234);
}

// Returns feedback matching transport sequence number.
std::optional<PacketResult> FindFeedback(
    const std::optional<TransportPacketsFeedback>& report,
    int64_t transport_sequence_number) {
  if (!report.has_value()) {
    return std::nullopt;
  }
  for (const PacketResult& packet_info : report->packet_feedbacks) {
    if (packet_info.sent_packet.sequence_number == transport_sequence_number) {
      return packet_info;
    }
  }
  return std::nullopt;
}

}  // namespace

class TransportFeedbackAdapterTest : public ::testing::TestWithParam<bool> {
 public:
  bool UseRfc8888CongestionControlFeedback() const { return GetParam(); }

  std::optional<TransportPacketsFeedback> CreateAndProcessFeedback(
      std::span<const PacketTemplate> packets,
      TransportFeedbackAdapter& adapter,
      std::optional<Timestamp> feedback_receive_time = std::nullopt) {
    Timestamp receive_time = feedback_receive_time.value_or(TimeNow());
    if (UseRfc8888CongestionControlFeedback()) {
      rtcp::CongestionControlFeedback rtcp_feedback =
          BuildRtcpCongestionControlFeedbackPacket(packets);
      return adapter.ProcessCongestionControlFeedback(rtcp_feedback,
                                                      receive_time);
    } else {
      rtcp::TransportFeedback rtcp_feedback =
          BuildRtcpTransportFeedbackPacket(packets);
      return adapter.ProcessTransportFeedback(rtcp_feedback, receive_time);
    }
  }
};

INSTANTIATE_TEST_SUITE_P(FeedbackFormats,
                         TransportFeedbackAdapterTest,
                         Bool(),
                         [](TestParamInfo<bool> param) {
                           if (param.param)
                             return "CongestionControlFeedback";
                           else
                             return "TransportFeedback";
                         });

TEST_P(TransportFeedbackAdapterTest, AdaptsFeedbackAndPopulatesSendTimes) {
  TransportFeedbackAdapter adapter;
  std::vector<PacketTemplate> packets =
      CreatePacketTemplates(/*number_of_ssrcs=*/2, /*packets_per_ssrc=*/3);

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());
    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  std::optional<TransportPacketsFeedback> adapted_feedback =
      CreateAndProcessFeedback(packets, adapter);
  ComparePacketFeedbackVectors(packets, adapted_feedback->packet_feedbacks);
}

TEST_P(TransportFeedbackAdapterTest, FeedbackVectorReportsUnreceived) {
  TransportFeedbackAdapter adapter;

  std::vector<PacketTemplate> sent_packets =
      CreatePacketTemplates(/*number_of_ssrcs=*/2, /*packets_per_ssrc=*/3);

  for (const PacketTemplate& packet : sent_packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());
    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  // Note: Important to include the last packet per SSRC, as only unreceived
  // packets in between received packets can be inferred.
  sent_packets[1].receive_timestamp = Timestamp::PlusInfinity();
  sent_packets[4].receive_timestamp = Timestamp::PlusInfinity();
  std::optional<TransportPacketsFeedback> adapted_feedback =
      CreateAndProcessFeedback(sent_packets, adapter);

  ComparePacketFeedbackVectors(sent_packets,
                               adapted_feedback->packet_feedbacks);
}

TEST_P(TransportFeedbackAdapterTest, HandlesDroppedPackets) {
  TransportFeedbackAdapter adapter;

  std::vector<PacketTemplate> packets =
      CreatePacketTemplates(/*number_of_ssrcs=*/2, /*packets_per_ssrc=*/2,
                            /*first_transport_sequence_number=*/0);

  const uint16_t kSendSideDropBefore = 1;
  const uint16_t kReceiveSideDropAfter = 3;

  std::vector<PacketTemplate> sent_packets;
  for (const PacketTemplate& packet : packets) {
    if (packet.transport_sequence_number >= kSendSideDropBefore) {
      sent_packets.push_back(packet);
    }
  }
  for (const PacketTemplate& packet : sent_packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());
    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  std::vector<PacketTemplate> received_packets;
  for (const PacketTemplate& packet : packets) {
    if (packet.transport_sequence_number <= kReceiveSideDropAfter) {
      received_packets.push_back(packet);
    }
  }
  std::optional<TransportPacketsFeedback> adapted_feedback =
      CreateAndProcessFeedback(received_packets, adapter);

  std::vector<PacketTemplate> expected_packets(
      packets.begin() + kSendSideDropBefore,
      packets.begin() + kReceiveSideDropAfter + 1);
  // Packets that have timed out on the send-side have lost the
  // information stored on the send-side. And they will not be reported to
  // observers since we won't know that they come from the same networks.
  ComparePacketFeedbackVectors(expected_packets,
                               adapted_feedback->packet_feedbacks);
}

// Send packets on two SSRCs, and drop all packets on one of them.
// Expect TransportFeedbackAdapter to detect such missing packets.
// This test is trivial for TransportFeedback RTCP message where packets are
// identified by transport sequence number, and missing numbers is the primary
// way to report and track dropped packets.
// However for CongestionControl RTCP message that is not natural - when no
// packets are received on certain SSRC, such SSRC is not included into the
// report, yet TransportFeedbackAdapter still can treat such packets as lost.
TEST_P(TransportFeedbackAdapterTest, HandlesDroppedPacketsFromAnSsrc) {
  constexpr uint32_t kSsrc1 = 123;
  constexpr uint32_t kSsrc2 = 456;
  TransportFeedbackAdapter adapter;

  std::vector<PacketTemplate> packets = {
      {.ssrc = kSsrc1,
       .transport_sequence_number = 1,
       .rtp_sequence_number = 101,
       .send_timestamp = Timestamp::Millis(1'200),
       .receive_timestamp = Timestamp::Millis(100)},
      {.ssrc = kSsrc2,
       .transport_sequence_number = 2,
       .rtp_sequence_number = 201,
       .send_timestamp = Timestamp::Millis(1'210)},
      {.ssrc = kSsrc2,
       .transport_sequence_number = 3,
       .rtp_sequence_number = 202,
       .send_timestamp = Timestamp::Millis(1'220)},
      {.ssrc = kSsrc1,
       .transport_sequence_number = 4,
       .rtp_sequence_number = 102,
       .send_timestamp = Timestamp::Millis(1'230),
       .receive_timestamp = Timestamp::Millis(130)}};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());
    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  std::array<PacketTemplate, 2> received_packets = {packets[0], packets[3]};
  std::optional<TransportPacketsFeedback> adapted_feedback =
      CreateAndProcessFeedback(received_packets, adapter);

  ComparePacketFeedbackVectors(packets, adapted_feedback->packet_feedbacks);
}

TEST_P(TransportFeedbackAdapterTest, FeedbackReportsIfPacketIsAudio) {
  TransportFeedbackAdapter adapter;

  PacketTemplate packets[] = {
      {.receive_timestamp = TimeNow(), .is_audio = true}};
  PacketTemplate& packet = packets[0];

  adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                    /*overhead=*/0u, TimeNow());
  adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                           packet.send_timestamp.ms()));

  std::optional<TransportPacketsFeedback> adapted_feedback =
      CreateAndProcessFeedback(packets, adapter);
  ASSERT_THAT(adapted_feedback->packet_feedbacks, SizeIs(1));
  EXPECT_TRUE(adapted_feedback->packet_feedbacks[0].sent_packet.audio);
}

TEST_P(TransportFeedbackAdapterTest, ReceiveTimeWrapsBothWays) {
  TransportFeedbackAdapter adapter;

  TimeDelta kHighArrivalTime =
      rtcp::TransportFeedback::kDeltaTick * (1 << 8) * ((1 << 23) - 1);

  std::vector<PacketTemplate> packets = {
      {.transport_sequence_number = 0,
       .rtp_sequence_number = 102,
       .receive_timestamp =
           Timestamp::Zero() + kHighArrivalTime + TimeDelta::Millis(64)},
      {.transport_sequence_number = 1,
       .rtp_sequence_number = 103,
       .receive_timestamp =
           Timestamp::Zero() + kHighArrivalTime - TimeDelta::Millis(64)},
      {.transport_sequence_number = 2,
       .rtp_sequence_number = 104,
       .receive_timestamp = Timestamp::Zero() + kHighArrivalTime}};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());
    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  for (size_t i = 0; i < packets.size(); ++i) {
    std::vector<PacketTemplate> received_packets = {packets[i]};

    std::optional<TransportPacketsFeedback> result;
    if (UseRfc8888CongestionControlFeedback()) {
      rtcp::CongestionControlFeedback feedback =
          BuildRtcpCongestionControlFeedbackPacket(received_packets);
      Buffer raw_packet = feedback.Build();
      rtcp::CommonHeader header;
      ASSERT_TRUE(header.Parse(raw_packet.data(), raw_packet.size()));
      rtcp::CongestionControlFeedback parsed_feedback;
      ASSERT_TRUE(parsed_feedback.Parse(header));
      result =
          adapter.ProcessCongestionControlFeedback(parsed_feedback, TimeNow());
    } else {
      rtcp::TransportFeedback feedback =
          BuildRtcpTransportFeedbackPacket(received_packets);
      Buffer raw_packet = feedback.Build();
      std::unique_ptr<rtcp::TransportFeedback> parsed_feedback =
          rtcp::TransportFeedback::ParseFrom(raw_packet.data(),
                                             raw_packet.size());
      ASSERT_THAT(parsed_feedback, NotNull());
      result = adapter.ProcessTransportFeedback(*parsed_feedback, TimeNow());
    }
    ASSERT_TRUE(result.has_value());
    ComparePacketFeedbackVectors(received_packets, result->packet_feedbacks);
  }
}

TEST_P(TransportFeedbackAdapterTest, HandlesArrivalReordering) {
  TransportFeedbackAdapter adapter;

  std::vector<PacketTemplate> packets = {
      {.transport_sequence_number = 0,
       .rtp_sequence_number = 101,
       .send_timestamp = Timestamp::Millis(200),
       .receive_timestamp = Timestamp::Millis(120)},
      {.transport_sequence_number = 1,
       .rtp_sequence_number = 102,
       .send_timestamp = Timestamp::Millis(210),
       .receive_timestamp = Timestamp::Millis(110)},
      {.transport_sequence_number = 2,
       .rtp_sequence_number = 103,
       .send_timestamp = Timestamp::Millis(220),
       .receive_timestamp = Timestamp::Millis(100)}};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());
    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  // Adapter keeps the packets ordered by sequence number (which is itself
  // assigned by the order of transmission). Reordering by some other criteria,
  // eg. arrival time, is up to the observers.
  std::optional<TransportPacketsFeedback> adapted_feedback =
      CreateAndProcessFeedback(packets, adapter);
  ComparePacketFeedbackVectors(packets, adapted_feedback->packet_feedbacks);
}

TEST_P(TransportFeedbackAdapterTest, IgnoreDuplicatePacketSentCalls) {
  TransportFeedbackAdapter adapter;

  PacketTemplate packet = {};
  // Add a packet and then mark it as sent.
  adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info, 0u,
                    TimeNow());
  std::optional<SentPacket> sent_packet = adapter.ProcessSentPacket(
      SentPacketInfo(packet.transport_sequence_number,
                     packet.send_timestamp.ms(), PacketInfo()));
  EXPECT_TRUE(sent_packet.has_value());

  // Call ProcessSentPacket() again with the same sequence number. This packet
  // has already been marked as sent and the call should be ignored.
  std::optional<SentPacket> duplicate_packet = adapter.ProcessSentPacket(
      SentPacketInfo(packet.transport_sequence_number,
                     packet.send_timestamp.ms(), PacketInfo()));
  EXPECT_FALSE(duplicate_packet.has_value());
}

TEST_P(TransportFeedbackAdapterTest,
       SendReceiveTimeDiffTimeContinuouseBetweenFeedback) {
  TransportFeedbackAdapter adapter;

  PacketTemplate packets[] = {{.transport_sequence_number = 1,
                               .rtp_sequence_number = 101,
                               .send_timestamp = Timestamp::Millis(100),
                               .pacing_info = kPacingInfo0,
                               .receive_timestamp = Timestamp::Millis(200)},
                              {.transport_sequence_number = 2,
                               .rtp_sequence_number = 102,
                               .send_timestamp = Timestamp::Millis(110),
                               .pacing_info = kPacingInfo0,
                               .receive_timestamp = Timestamp::Millis(210)}};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());

    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  std::optional<TransportPacketsFeedback> adapted_feedback_1 =
      CreateAndProcessFeedback(std::vector<PacketTemplate>({packets[0]}),
                               adapter);
  std::optional<TransportPacketsFeedback> adapted_feedback_2 =
      CreateAndProcessFeedback(std::vector<PacketTemplate>({packets[1]}),
                               adapter);

  ASSERT_EQ(adapted_feedback_1->packet_feedbacks.size(),
            adapted_feedback_2->packet_feedbacks.size());
  ASSERT_THAT(adapted_feedback_1->packet_feedbacks, SizeIs(1));
  EXPECT_EQ((adapted_feedback_1->packet_feedbacks[0].receive_time -
             adapted_feedback_1->packet_feedbacks[0].sent_packet.send_time)
                .RoundTo(TimeDelta::Millis(1)),
            (adapted_feedback_2->packet_feedbacks[0].receive_time -
             adapted_feedback_2->packet_feedbacks[0].sent_packet.send_time)
                .RoundTo(TimeDelta::Millis(1)));
}

TEST_P(TransportFeedbackAdapterTest, ProcessSentPacketIncreaseOutstandingData) {
  TransportFeedbackAdapter adapter;

  PacketTemplate packet_1 = {.transport_sequence_number = 1,
                             .packet_size = DataSize::Bytes(200)};
  PacketTemplate packet_2 = {.transport_sequence_number = 2,
                             .packet_size = DataSize::Bytes(300)};
  adapter.AddPacket(CreatePacketToSend(packet_1), packet_1.pacing_info,
                    /*overhead=*/0u, TimeNow());
  std::optional<SentPacket> sent_packet_1 =
      adapter.ProcessSentPacket(SentPacketInfo(
          packet_1.transport_sequence_number, packet_1.send_timestamp.ms()));

  ASSERT_TRUE(sent_packet_1.has_value());
  EXPECT_EQ(sent_packet_1->sequence_number, packet_1.transport_sequence_number);
  // Only one packet in flight.
  EXPECT_EQ(sent_packet_1->data_in_flight, packet_1.packet_size);
  EXPECT_EQ(adapter.GetOutstandingData(), packet_1.packet_size);

  adapter.AddPacket(CreatePacketToSend(packet_2), packet_2.pacing_info,
                    /*overhead=*/0u, TimeNow());
  std::optional<SentPacket> sent_packet_2 =
      adapter.ProcessSentPacket(SentPacketInfo(
          packet_2.transport_sequence_number, packet_2.send_timestamp.ms()));

  ASSERT_TRUE(sent_packet_2.has_value());
  // Two packets in flight.
  EXPECT_EQ(sent_packet_2->data_in_flight,
            packet_1.packet_size + packet_2.packet_size);

  EXPECT_EQ(adapter.GetOutstandingData(),
            packet_1.packet_size + packet_2.packet_size);
}

TEST_P(TransportFeedbackAdapterTest, TransportPacketFeedbackHasDataInFlight) {
  TransportFeedbackAdapter adapter;

  const PacketTemplate packets[] = {
      {
          .transport_sequence_number = 1,
          .rtp_sequence_number = 101,
          .packet_size = DataSize::Bytes(200),
          .send_timestamp = Timestamp::Millis(100),
          .pacing_info = kPacingInfo0,
          .receive_timestamp = Timestamp::Millis(200),
      },
      {
          .transport_sequence_number = 2,
          .rtp_sequence_number = 102,
          .packet_size = DataSize::Bytes(300),
          .send_timestamp = Timestamp::Millis(110),
          .pacing_info = kPacingInfo0,
          .receive_timestamp = Timestamp::Millis(210),
      }};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());

    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  std::optional<TransportPacketsFeedback> adapted_feedback_1 =
      CreateAndProcessFeedback(std::span(&packets[0], 1), adapter);
  std::optional<TransportPacketsFeedback> adapted_feedback_2 =
      CreateAndProcessFeedback(std::span(&packets[1], 1), adapter);
  EXPECT_EQ(adapted_feedback_1->data_in_flight, packets[1].packet_size);
  EXPECT_EQ(adapted_feedback_2->data_in_flight, DataSize::Zero());
}

TEST_P(TransportFeedbackAdapterTest,
       PacketsInLostFeedbackAreNotReportedAsLost) {
  TransportFeedbackAdapter adapter;

  std::vector<PacketTemplate> packets = {
      {.transport_sequence_number = 1,
       .rtp_sequence_number = 101,
       .send_timestamp = Timestamp::Millis(100),
       .receive_timestamp = Timestamp::Millis(120)},
      {.transport_sequence_number = 2,
       .rtp_sequence_number = 102,
       .send_timestamp = Timestamp::Millis(110),
       .receive_timestamp = Timestamp::Millis(130)},
      {.transport_sequence_number = 3,
       .rtp_sequence_number = 103,
       .send_timestamp = Timestamp::Millis(120),
       .receive_timestamp = Timestamp::Millis(140)},
      {.transport_sequence_number = 4,
       .rtp_sequence_number = 104,
       .send_timestamp = Timestamp::Millis(130),
       .receive_timestamp = Timestamp::Millis(150)}};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());
    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  // Feedback 1: Covers packet 1
  std::vector<PacketTemplate> feedback1_packets = {packets[0]};
  CreateAndProcessFeedback(feedback1_packets, adapter);

  // Feedback 2 (Lost network packet, never processed): would cover packet 2.

  // Feedback 3: Covers packet 3
  std::vector<PacketTemplate> feedback3_packets = {packets[2]};
  std::optional<TransportPacketsFeedback> adapted_feedback3 =
      CreateAndProcessFeedback(feedback3_packets, adapter);

  // Packet 2 is not reported as lost.
  EXPECT_FALSE(FindFeedback(adapted_feedback3, 2).has_value());

  // Feedback 4: Covers packet 4
  std::vector<PacketTemplate> feedback4_packets = {packets[3]};
  std::optional<TransportPacketsFeedback> adapted_feedback4 =
      CreateAndProcessFeedback(feedback4_packets, adapter);

  // Both CCFB and TWCC never infer packet 2 as lost unless explicitly skipped
  // within the sequence number range of a single received feedback packet.
  EXPECT_FALSE(FindFeedback(adapted_feedback4, 2).has_value());
}

TEST_P(TransportFeedbackAdapterTest, HandlesReorderedFeedbackPackets) {
  TransportFeedbackAdapter adapter;

  PacketTemplate packet_1 = {.transport_sequence_number = 1,
                             .rtp_sequence_number = 101,
                             .send_timestamp = Timestamp::Millis(100),
                             .receive_timestamp = Timestamp::Millis(120)};

  PacketTemplate packet_2 = {.transport_sequence_number = 2,
                             .rtp_sequence_number = 102,
                             .send_timestamp = Timestamp::Millis(110),
                             .receive_timestamp = Timestamp::Millis(130)};

  adapter.AddPacket(CreatePacketToSend(packet_1), packet_1.pacing_info,
                    /*overhead=*/0u, TimeNow());
  adapter.ProcessSentPacket(SentPacketInfo(packet_1.transport_sequence_number,
                                           packet_1.send_timestamp.ms()));
  adapter.AddPacket(CreatePacketToSend(packet_2), packet_2.pacing_info,
                    /*overhead=*/0u, TimeNow());
  adapter.ProcessSentPacket(SentPacketInfo(packet_2.transport_sequence_number,
                                           packet_2.send_timestamp.ms()));

  // Process the later feedback packet first (reordered)
  std::optional<TransportPacketsFeedback> adapted_feedback2 =
      CreateAndProcessFeedback(
          {{packet_2}}, adapter,
          /*feedback_receive_time=*/Timestamp::Millis(1000));
  ASSERT_THAT(adapted_feedback2->packet_feedbacks, SizeIs(1));

  // Process the earlier feedback packet 10ms later due to reordering.
  std::optional<TransportPacketsFeedback> adapted_feedback1 =
      CreateAndProcessFeedback(
          {{packet_1}}, adapter,
          /*feedback_receive_time=*/Timestamp::Millis(1010));
  ASSERT_THAT(adapted_feedback1->packet_feedbacks, SizeIs(1));

  const PacketResult& result2 = adapted_feedback2->packet_feedbacks[0];
  const PacketResult& result1 = adapted_feedback1->packet_feedbacks[0];

  // Even though processed out-of-order, the offset between send and receive
  // time should be identical within 1ms (due to compact NTP fractional tick
  // precision limits).
  EXPECT_THAT(result2.receive_time - result2.sent_packet.send_time,
              Near(result1.receive_time - result1.sent_packet.send_time));
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     CongestionControlFeedbackResultHasEcn) {
  TransportFeedbackAdapter adapter;

  const PacketTemplate packets[] = {
      {
          .transport_sequence_number = 1,
          .rtp_sequence_number = 101,
          .ecn = EcnMarking::kCe,
          .send_timestamp = Timestamp::Millis(100),
          .receive_timestamp = Timestamp::Millis(200),
      },
      {
          .transport_sequence_number = 2,
          .rtp_sequence_number = 102,
          .ecn = EcnMarking::kEct1,
          .send_timestamp = Timestamp::Millis(110),
          .receive_timestamp = Timestamp::Millis(210),
      }};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());

    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  rtcp::CongestionControlFeedback rtcp_feedback =
      BuildRtcpCongestionControlFeedbackPacket(packets);
  std::optional<TransportPacketsFeedback> adapted_feedback =
      adapter.ProcessCongestionControlFeedback(rtcp_feedback, TimeNow());

  ASSERT_THAT(adapted_feedback->packet_feedbacks, SizeIs(2));
  EXPECT_THAT(adapted_feedback->packet_feedbacks[0].ecn, EcnMarking::kCe);
  EXPECT_THAT(adapted_feedback->packet_feedbacks[1].ecn, EcnMarking::kEct1);
  EXPECT_FALSE(adapted_feedback->HasPacketWithBleachedEct1());
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     CongestionControlFeedbackResultPassSentWithEct1PerPacket) {
  TransportFeedbackAdapter adapter;

  const PacketTemplate packets[] = {
      {.transport_sequence_number = 1,
       .rtp_sequence_number = 101,
       .send_as_ect1 = true,
       .send_timestamp = Timestamp::Millis(100),
       .receive_timestamp = Timestamp::Millis(200)},
      {.transport_sequence_number = 2,
       .rtp_sequence_number = 102,
       .send_as_ect1 = false,
       .send_timestamp = Timestamp::Millis(110),
       .receive_timestamp = Timestamp::Millis(210)}};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());

    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  rtcp::CongestionControlFeedback rtcp_feedback =
      BuildRtcpCongestionControlFeedbackPacket(packets);
  std::optional<TransportPacketsFeedback> adapted_feedback =
      adapter.ProcessCongestionControlFeedback(rtcp_feedback, TimeNow());

  ASSERT_THAT(adapted_feedback->packet_feedbacks, SizeIs(2));
  EXPECT_TRUE(adapted_feedback->packet_feedbacks[0].sent_with_ect1);
  EXPECT_FALSE(adapted_feedback->packet_feedbacks[1].sent_with_ect1);
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     ReportBleachedEct1IfEct1PacketIsReceivedAsNotEct) {
  TransportFeedbackAdapter adapter;

  const PacketTemplate packets[] = {
      {
          .transport_sequence_number = 1,
          .rtp_sequence_number = 101,
          .ecn = EcnMarking::kCe,
          .send_timestamp = Timestamp::Millis(100),
          .receive_timestamp = Timestamp::Millis(200),
      },
      {
          .transport_sequence_number = 2,
          .rtp_sequence_number = 102,
          .ecn = EcnMarking::kNotEct,
          .send_timestamp = Timestamp::Millis(110),
          .receive_timestamp = Timestamp::Millis(210),
      }};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());

    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  rtcp::CongestionControlFeedback rtcp_feedback =
      BuildRtcpCongestionControlFeedbackPacket(packets);
  std::optional<TransportPacketsFeedback> adapted_feedback =
      adapter.ProcessCongestionControlFeedback(rtcp_feedback, TimeNow());
  EXPECT_TRUE(adapted_feedback->HasPacketWithBleachedEct1());
  ASSERT_THAT(adapted_feedback->packet_feedbacks, SizeIs(2));
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     DoesNotReportBleachedEct1IfNotEctPacketIsReceivedAsNotEct) {
  TransportFeedbackAdapter adapter;

  // A packet that was sent as Not-ECT is expected to be received as Not-ECT.
  // That says nothing about whether the path bleaches ECT(1).
  const PacketTemplate packets[] = {{
      .transport_sequence_number = 1,
      .rtp_sequence_number = 101,
      .send_as_ect1 = false,
      .ecn = EcnMarking::kNotEct,
      .send_timestamp = Timestamp::Millis(100),
      .receive_timestamp = Timestamp::Millis(200),
  }};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());

    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  rtcp::CongestionControlFeedback rtcp_feedback =
      BuildRtcpCongestionControlFeedbackPacket(packets);
  std::optional<TransportPacketsFeedback> adapted_feedback =
      adapter.ProcessCongestionControlFeedback(rtcp_feedback, TimeNow());
  ASSERT_THAT(adapted_feedback->packet_feedbacks, SizeIs(1));
  EXPECT_FALSE(adapted_feedback->HasPacketWithBleachedEct1());
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     DoesNotReportBleachedEct1IfEct1PacketIsLost) {
  TransportFeedbackAdapter adapter;

  // A lost packet is reported with a defaulted Not-ECT marking. Treating that
  // as bleaching would turn every burst of loss into a permanent verdict that
  // the path does not support ECN.
  const PacketTemplate packets[] = {
      {
          .transport_sequence_number = 1,
          .rtp_sequence_number = 101,
          .send_as_ect1 = true,
          .ecn = EcnMarking::kEct1,
          .send_timestamp = Timestamp::Millis(100),
          .receive_timestamp = Timestamp::Millis(200),
      },
      {
          .transport_sequence_number = 2,
          .rtp_sequence_number = 102,
          .send_as_ect1 = true,
          .send_timestamp = Timestamp::Millis(110),
          .receive_timestamp = Timestamp::PlusInfinity(),
      }};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());

    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  rtcp::CongestionControlFeedback rtcp_feedback =
      BuildRtcpCongestionControlFeedbackPacket(packets);
  std::optional<TransportPacketsFeedback> adapted_feedback =
      adapter.ProcessCongestionControlFeedback(rtcp_feedback, TimeNow());
  ASSERT_THAT(adapted_feedback->packet_feedbacks, SizeIs(2));
  ASSERT_FALSE(adapted_feedback->packet_feedbacks[1].IsReceived());
  EXPECT_FALSE(adapted_feedback->HasPacketWithBleachedEct1());
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     CongestionControlFeedbackResultReportsLostPacketOnce) {
  TransportFeedbackAdapter adapter;

  const PacketTemplate packets[] = {
      {.transport_sequence_number = 1,
       .rtp_sequence_number = 101,
       .send_timestamp = Timestamp::Millis(100),
       .receive_timestamp = Timestamp::Millis(200)},
      {.transport_sequence_number = 2,
       .rtp_sequence_number = 102,
       .send_timestamp = Timestamp::Millis(110),
       .receive_timestamp = Timestamp::MinusInfinity()},
      {.transport_sequence_number = 3,
       .rtp_sequence_number = 103,
       .send_timestamp = Timestamp::Millis(120),
       .receive_timestamp = Timestamp::Millis(210)}};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());

    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  rtcp::CongestionControlFeedback rtcp_feedback =
      BuildRtcpCongestionControlFeedbackPacket(packets);
  std::optional<PacketResult> packet_feedback = FindFeedback(
      adapter.ProcessCongestionControlFeedback(rtcp_feedback, TimeNow()),
      /*transport_sequence_number=*/2);
  ASSERT_TRUE(packet_feedback.has_value());
  EXPECT_FALSE(packet_feedback->IsReceived());
  EXPECT_TRUE(packet_feedback->reported_lost_for_the_first_time);

  // Process the same report again.
  packet_feedback = FindFeedback(
      adapter.ProcessCongestionControlFeedback(rtcp_feedback, TimeNow()),
      /*transport_sequence_number=*/2);
  ASSERT_TRUE(packet_feedback.has_value());
  EXPECT_FALSE(packet_feedback->IsReceived());
  EXPECT_FALSE(packet_feedback->reported_lost_for_the_first_time);
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     CongestionControlFeedbackResultReportsImplicitlyLostPacketOnce) {
  TransportFeedbackAdapter adapter;

  PacketTemplate packets[] = {{.ssrc = 1,
                               .transport_sequence_number = 1,
                               .rtp_sequence_number = 101,
                               .send_timestamp = Timestamp::Millis(100)},
                              {.ssrc = 2,
                               .transport_sequence_number = 2,
                               .rtp_sequence_number = 201,
                               .send_timestamp = Timestamp::Millis(110)},
                              {.ssrc = 1,
                               .transport_sequence_number = 3,
                               .rtp_sequence_number = 102,
                               .send_timestamp = Timestamp::Millis(120)},
                              {.ssrc = 2,
                               .transport_sequence_number = 4,
                               .rtp_sequence_number = 202,
                               .send_timestamp = Timestamp::Millis(120)}};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());

    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  // Produce feedback where 2nd packet is lost.
  packets[0].receive_timestamp = Timestamp::Millis(200);
  packets[2].receive_timestamp = Timestamp::Millis(220);
  std::vector<PacketTemplate> feedback_1 = {packets[0], packets[2]};
  std::optional<PacketResult> packet_feedback = FindFeedback(
      adapter.ProcessCongestionControlFeedback(
          BuildRtcpCongestionControlFeedbackPacket(feedback_1), TimeNow()),
      /*transport_sequence_number=*/2);
  ASSERT_TRUE(packet_feedback.has_value());
  EXPECT_FALSE(packet_feedback->IsReceived());

  // Produce feedback where 2nd packet is reported lost and 4th packet is
  // received.
  packets[3].receive_timestamp = Timestamp::Millis(240);
  std::vector<PacketTemplate> feedback_2 = {packets[1], packets[3]};
  rtcp::CongestionControlFeedback rtcp_feedback =
      BuildRtcpCongestionControlFeedbackPacket(feedback_2);
  // 2nd packet is still lost.
  packet_feedback = FindFeedback(
      adapter.ProcessCongestionControlFeedback(rtcp_feedback, TimeNow()),
      /*transport_sequence_number=*/2);
  ASSERT_TRUE(packet_feedback.has_value());
  EXPECT_FALSE(packet_feedback->IsReceived());
  EXPECT_FALSE(packet_feedback->reported_lost_for_the_first_time);
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     CongestionControlFeedbackResultReportsRecoveredPacketOnce) {
  TransportFeedbackAdapter adapter;

  PacketTemplate packets[] = {{.transport_sequence_number = 1,
                               .rtp_sequence_number = 101,
                               .send_timestamp = Timestamp::Millis(100)},
                              {.transport_sequence_number = 2,
                               .rtp_sequence_number = 102,
                               .send_timestamp = Timestamp::Millis(110)},
                              {.transport_sequence_number = 3,
                               .rtp_sequence_number = 103,
                               .send_timestamp = Timestamp::Millis(120)}};

  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead=*/0u, TimeNow());

    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  // Produce feedback where 2nd packet is lost.
  packets[0].receive_timestamp = Timestamp::Millis(200);
  packets[2].receive_timestamp = Timestamp::Millis(220);
  std::optional<PacketResult> packet_feedback = FindFeedback(
      adapter.ProcessCongestionControlFeedback(
          BuildRtcpCongestionControlFeedbackPacket(packets), TimeNow()),
      /*transport_sequence_number=*/2);
  ASSERT_TRUE(packet_feedback.has_value());
  EXPECT_FALSE(packet_feedback->IsReceived());

  // Produce feedback where 2nd packet is received.
  packets[1].receive_timestamp = Timestamp::Millis(240);
  rtcp::CongestionControlFeedback rtcp_feedback =
      BuildRtcpCongestionControlFeedbackPacket(packets);
  packet_feedback = FindFeedback(
      adapter.ProcessCongestionControlFeedback(rtcp_feedback, TimeNow()),
      /*transport_sequence_number=*/2);
  ASSERT_TRUE(packet_feedback.has_value());
  EXPECT_TRUE(packet_feedback->IsReceived());
  EXPECT_TRUE(packet_feedback->reported_recovered_for_the_first_time);

  // Process the same report again.
  // Packet either shouldn't be reported again, or, if reported, shouldn't be
  // set as recovered again.
  packet_feedback = FindFeedback(
      adapter.ProcessCongestionControlFeedback(rtcp_feedback, TimeNow()),
      /*transport_sequence_number=*/2);
  if (packet_feedback.has_value()) {
    EXPECT_TRUE(packet_feedback->IsReceived());
    EXPECT_FALSE(packet_feedback->reported_recovered_for_the_first_time);
  }
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     ClampsExcessiveArrivalTimeOffsetToMaxExpectedAto) {
  SimulatedClock clock(Timestamp::Millis(1000));
  TransportFeedbackAdapter adapter;

  std::vector<PacketTemplate> packets = {
      {.ssrc = 1234,
       .transport_sequence_number = 1,
       .rtp_sequence_number = 101,
       .send_timestamp = Timestamp::Millis(100),
       .receive_timestamp = Timestamp::Millis(150)},
      {.ssrc = 1234,
       .transport_sequence_number = 2,
       .rtp_sequence_number = 102,
       .send_timestamp = Timestamp::Millis(120),
       .receive_timestamp = Timestamp::Millis(180)},
  };

  for (const auto& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead_bytes=*/0u, TimeNow());
    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  // First feedback at t = 200ms with report timestamp 150ms.
  std::vector<PacketTemplate> feedback_1 = {packets[0]};
  adapter.ProcessCongestionControlFeedback(
      BuildRtcpCongestionControlFeedbackPacket(feedback_1),
      Timestamp::Millis(200));

  // Second feedback at t = 230ms with report timestamp 180ms (feedback_delta =
  // 30ms). But reported arrival_time_offset is 400ms (exceeding
  // feedback_delta).
  rtcp::CongestionControlFeedback::PacketInfo packet_info = {
      .ssrc = 1234,
      .sequence_number = 102,
      .arrival_time_offset = TimeDelta::Millis(400),
      .ecn = EcnMarking::kNotEct};
  uint32_t compact_ntp =
      CompactNtp(clock.ConvertTimestampToNtpTime(Timestamp::Millis(180)));
  rtcp::CongestionControlFeedback feedback_2({packet_info}, compact_ntp);

  std::optional<TransportPacketsFeedback> result =
      adapter.ProcessCongestionControlFeedback(feedback_2,
                                               Timestamp::Millis(230));
  ASSERT_TRUE(result.has_value());
  std::optional<PacketResult> packet_feedback =
      FindFeedback(result, /*transport_sequence_number=*/2);
  ASSERT_TRUE(packet_feedback.has_value());
  ASSERT_TRUE(packet_feedback->arrival_time_offset.has_value());
  // The arrival_time_offset should be clamped to max expected ATO
  // (feedback_delta + 10ms = 40ms) rather than remaining 400ms.
  EXPECT_LE(*packet_feedback->arrival_time_offset, TimeDelta::Millis(40));
  EXPECT_FALSE(packet_feedback->ambiguous_receive_time);
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     AllowsSmallArrivalTimeOffsetExcessWithinSlack) {
  SimulatedClock clock(Timestamp::Millis(1000));
  TransportFeedbackAdapter adapter;

  std::vector<PacketTemplate> packets = {
      {.ssrc = 1234,
       .transport_sequence_number = 1,
       .rtp_sequence_number = 101,
       .send_timestamp = Timestamp::Millis(100),
       .receive_timestamp = Timestamp::Millis(150)},
      {.ssrc = 1234,
       .transport_sequence_number = 2,
       .rtp_sequence_number = 102,
       .send_timestamp = Timestamp::Millis(120),
       .receive_timestamp = Timestamp::Millis(180)},
  };

  for (const auto& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead_bytes=*/0u, TimeNow());
    adapter.ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                             packet.send_timestamp.ms()));
  }

  // First feedback at t = 200ms with report timestamp 150ms.
  std::vector<PacketTemplate> feedback_1 = {packets[0]};
  adapter.ProcessCongestionControlFeedback(
      BuildRtcpCongestionControlFeedbackPacket(feedback_1),
      Timestamp::Millis(200));

  // Second feedback at t = 230ms with report timestamp 180ms (feedback_delta =
  // 30ms). Reported arrival_time_offset is 35ms (exceeds feedback_delta by 5ms,
  // within the 10ms slack and below feedback_send_time_delta of 110ms).
  rtcp::CongestionControlFeedback::PacketInfo packet_info = {
      .ssrc = 1234,
      .sequence_number = 102,
      .arrival_time_offset = TimeDelta::Millis(35),
      .ecn = EcnMarking::kNotEct};
  uint32_t compact_ntp =
      CompactNtp(clock.ConvertTimestampToNtpTime(Timestamp::Millis(180)));
  rtcp::CongestionControlFeedback feedback_2({packet_info}, compact_ntp);

  std::optional<TransportPacketsFeedback> result =
      adapter.ProcessCongestionControlFeedback(feedback_2,
                                               Timestamp::Millis(230));
  ASSERT_TRUE(result.has_value());
  std::optional<PacketResult> packet_feedback =
      FindFeedback(result, /*transport_sequence_number=*/2);
  ASSERT_TRUE(packet_feedback.has_value());
  EXPECT_EQ(packet_feedback->arrival_time_offset, TimeDelta::Millis(35));
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     RtpSeqWraparoundWithinHistoryWindowDoesNotCauseSpuriousLoss) {
  TransportFeedbackAdapter adapter;
  constexpr uint32_t kSsrc = 1234;

  // Send 3 packets; packet 2 (rtp_seq=100) is permanently lost and therefore
  // retained in `history_` and `rtp_to_transport_sequence_number_` for 60s.
  std::vector<PacketTemplate> initial_packets = {
      {.ssrc = kSsrc,
       .transport_sequence_number = 1,
       .rtp_sequence_number = 99,
       .send_timestamp = Timestamp::Millis(1000),
       .receive_timestamp = Timestamp::Millis(1020)},
      {.ssrc = kSsrc,
       .transport_sequence_number = 2,
       .rtp_sequence_number = 100,
       .send_timestamp = Timestamp::Millis(1010),
       .receive_timestamp = Timestamp::MinusInfinity()},
      {.ssrc = kSsrc,
       .transport_sequence_number = 3,
       .rtp_sequence_number = 101,
       .send_timestamp = Timestamp::Millis(1020),
       .receive_timestamp = Timestamp::Millis(1040)},
  };
  for (const PacketTemplate& packet : initial_packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead_bytes=*/0u, packet.send_timestamp);
    ASSERT_TRUE(
        adapter
            .ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                              packet.send_timestamp.ms()))
            .has_value());
  }
  std::optional<TransportPacketsFeedback> initial_fb =
      adapter.ProcessCongestionControlFeedback(
          BuildRtcpCongestionControlFeedbackPacket(initial_packets),
          Timestamp::Millis(1060));
  ASSERT_TRUE(initial_fb.has_value());
  ASSERT_THAT(initial_fb->packet_feedbacks, SizeIs(3));
  EXPECT_TRUE(initial_fb->packet_feedbacks[1].reported_lost_for_the_first_time);

  // Advance transport sequence numbers past 65,536 in steps < 32,768 (within
  // the 60s history window) to simulate 16-bit RTP sequence number wraparound.
  constexpr int64_t kStepSeqs[] = {20000, 40000, 60000};
  for (int64_t step_seq : kStepSeqs) {
    PacketTemplate step_pkt = {
        .ssrc = kSsrc,
        .transport_sequence_number = step_seq,
        .rtp_sequence_number = static_cast<uint16_t>(step_seq + 100),
        .send_timestamp = Timestamp::Millis(1000 + step_seq / 2),
        .receive_timestamp = Timestamp::Millis(1020 + step_seq / 2)};
    adapter.AddPacket(CreatePacketToSend(step_pkt), step_pkt.pacing_info,
                      /*overhead_bytes=*/0u, step_pkt.send_timestamp);
    ASSERT_TRUE(adapter
                    .ProcessSentPacket(
                        SentPacketInfo(step_pkt.transport_sequence_number,
                                       step_pkt.send_timestamp.ms()))
                    .has_value());
    ASSERT_TRUE(adapter
                    .ProcessCongestionControlFeedback(
                        BuildRtcpCongestionControlFeedbackPacket({{step_pkt}}),
                        Timestamp::Millis(1060 + step_seq / 2))
                    .has_value());
  }

  // 55s later (< 60s kSendTimeHistoryWindow), 16-bit RTP sequence numbers have
  // wrapped around (>= 65,536 transport packets later) and a fresh
  // non-retransmission packet reuses rtp_seq=100.
  std::vector<PacketTemplate> wrapped_packets = {
      {.ssrc = kSsrc,
       .transport_sequence_number = 65537,
       .rtp_sequence_number = 99,
       .send_timestamp = Timestamp::Millis(56000),
       .receive_timestamp = Timestamp::Millis(56020)},
      {.ssrc = kSsrc,
       .transport_sequence_number = 65538,
       .rtp_sequence_number = 100,
       .send_timestamp = Timestamp::Millis(56010),
       .receive_timestamp = Timestamp::Millis(56030)},
      {.ssrc = kSsrc,
       .transport_sequence_number = 65539,
       .rtp_sequence_number = 101,
       .send_timestamp = Timestamp::Millis(56020),
       .receive_timestamp = Timestamp::Millis(56040)},
  };
  for (const PacketTemplate& packet : wrapped_packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead_bytes=*/0u, packet.send_timestamp);
    ASSERT_TRUE(
        adapter
            .ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                              packet.send_timestamp.ms()))
            .has_value());
  }

  std::optional<TransportPacketsFeedback> wrapped_fb =
      adapter.ProcessCongestionControlFeedback(
          BuildRtcpCongestionControlFeedbackPacket(wrapped_packets),
          Timestamp::Millis(56060));
  ASSERT_TRUE(wrapped_fb.has_value());
  ASSERT_THAT(wrapped_fb->packet_feedbacks, SizeIs(3));
  for (size_t i = 0; i < wrapped_packets.size(); ++i) {
    const PacketResult& fb = wrapped_fb->packet_feedbacks[i];
    EXPECT_EQ(fb.sent_packet.sequence_number,
              wrapped_packets[i].transport_sequence_number);
    EXPECT_EQ(fb.sent_packet.send_time, wrapped_packets[i].send_timestamp);
    EXPECT_TRUE(fb.IsReceived());
    EXPECT_FALSE(fb.reported_lost_for_the_first_time);
    EXPECT_FALSE(fb.reported_recovered_for_the_first_time);
    EXPECT_FALSE(fb.ambiguous_receive_time);
  }
  EXPECT_EQ(wrapped_fb->data_in_flight, DataSize::Zero());
}

TEST(TransportFeedbackAdapterCongestionFeedbackTest,
     HistoryWindowEvictionDoesNotEraseNewerRtpMapping) {
  TransportFeedbackAdapter adapter;
  constexpr uint32_t kSsrc = 1234;

  // Original lost packet (rtp_seq=101) at t=1000ms followed by a received
  // packet (rtp_seq=102) so the CCFB report has a valid report timestamp.
  std::vector<PacketTemplate> initial_packets = {
      {.ssrc = kSsrc,
       .transport_sequence_number = 1,
       .rtp_sequence_number = 101,
       .send_timestamp = Timestamp::Millis(1000),
       .receive_timestamp = Timestamp::MinusInfinity()},
      {.ssrc = kSsrc,
       .transport_sequence_number = 2,
       .rtp_sequence_number = 102,
       .send_timestamp = Timestamp::Millis(1010),
       .receive_timestamp = Timestamp::Millis(1030)},
  };
  for (const PacketTemplate& packet : initial_packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead_bytes=*/0u, packet.send_timestamp);
    ASSERT_TRUE(
        adapter
            .ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                              packet.send_timestamp.ms()))
            .has_value());
  }
  std::optional<TransportPacketsFeedback> initial_fb =
      adapter.ProcessCongestionControlFeedback(
          BuildRtcpCongestionControlFeedbackPacket(initial_packets),
          Timestamp::Millis(1050));
  ASSERT_TRUE(initial_fb.has_value());
  ASSERT_THAT(initial_fb->packet_feedbacks, SizeIs(2));
  EXPECT_TRUE(initial_fb->packet_feedbacks[0].reported_lost_for_the_first_time);

  // Advance transport sequence numbers past 65,536 in steps < 32,768 (still
  // within the 60s window) so 16-bit RTP sequence numbers wrap around.
  constexpr int64_t kStepSeqs[] = {20000, 40000, 60000};
  for (int64_t step_seq : kStepSeqs) {
    PacketTemplate step_pkt = {
        .ssrc = kSsrc,
        .transport_sequence_number = step_seq,
        .rtp_sequence_number = static_cast<uint16_t>(step_seq + 101),
        .send_timestamp = Timestamp::Millis(1000 + step_seq / 2),
        .receive_timestamp = Timestamp::Millis(1020 + step_seq / 2)};
    adapter.AddPacket(CreatePacketToSend(step_pkt), step_pkt.pacing_info,
                      /*overhead_bytes=*/0u, step_pkt.send_timestamp);
    ASSERT_TRUE(adapter
                    .ProcessSentPacket(
                        SentPacketInfo(step_pkt.transport_sequence_number,
                                       step_pkt.send_timestamp.ms()))
                    .has_value());
    ASSERT_TRUE(adapter
                    .ProcessCongestionControlFeedback(
                        BuildRtcpCongestionControlFeedbackPacket({{step_pkt}}),
                        Timestamp::Millis(1060 + step_seq / 2))
                    .has_value());
  }

  // Wrapped packet at t=60500ms updates mapping to transport_seq=65537 while
  // transport_seq=1 is still in `history_` (age 59.5s <= 60s).
  PacketTemplate wrapped = {.ssrc = kSsrc,
                            .transport_sequence_number = 65537,
                            .rtp_sequence_number = 101,
                            .send_timestamp = Timestamp::Millis(60500),
                            .receive_timestamp = Timestamp::Millis(60520)};
  adapter.AddPacket(CreatePacketToSend(wrapped), wrapped.pacing_info,
                    /*overhead_bytes=*/0u, wrapped.send_timestamp);
  ASSERT_TRUE(
      adapter
          .ProcessSentPacket(SentPacketInfo(wrapped.transport_sequence_number,
                                            wrapped.send_timestamp.ms()))
          .has_value());

  // Adding packet 65538 at t=61500ms evicts transport_seq=1 (> 60s old) from
  // `history_`. This must not erase transport_seq=65537's mapping for
  // rtp_seq=101.
  PacketTemplate next = {.ssrc = kSsrc,
                         .transport_sequence_number = 65538,
                         .rtp_sequence_number = 102,
                         .send_timestamp = Timestamp::Millis(61500),
                         .receive_timestamp = Timestamp::Millis(61520)};
  adapter.AddPacket(CreatePacketToSend(next), next.pacing_info,
                    /*overhead_bytes=*/0u, next.send_timestamp);
  ASSERT_TRUE(adapter
                  .ProcessSentPacket(SentPacketInfo(
                      next.transport_sequence_number, next.send_timestamp.ms()))
                  .has_value());

  std::optional<TransportPacketsFeedback> fb =
      adapter.ProcessCongestionControlFeedback(
          BuildRtcpCongestionControlFeedbackPacket({{wrapped, next}}),
          Timestamp::Millis(61560));
  ASSERT_TRUE(fb.has_value());
  ASSERT_THAT(fb->packet_feedbacks, SizeIs(2));
  EXPECT_EQ(fb->packet_feedbacks[0].sent_packet.sequence_number, 65537);
  EXPECT_TRUE(fb->packet_feedbacks[0].IsReceived());
  EXPECT_FALSE(fb->packet_feedbacks[0].reported_lost_for_the_first_time);
  EXPECT_FALSE(fb->packet_feedbacks[0].ambiguous_receive_time);
  EXPECT_EQ(fb->packet_feedbacks[1].sent_packet.sequence_number, 65538);
  EXPECT_TRUE(fb->packet_feedbacks[1].IsReceived());
}

TEST(TransportFeedbackAdapterTest,
     AmbiguousReceiveTimeForRetransmissionWithoutRtx) {
  SimulatedClock clock(Timestamp::Millis(100));
  TransportFeedbackAdapter adapter;

  // Packet 1: Original audio packet
  PacketTemplate packet_1 = {
      .ssrc = 1234,
      .transport_sequence_number = 1,
      .rtp_sequence_number = 101,
      .send_timestamp = Timestamp::Millis(100),
      .receive_timestamp = Timestamp::Millis(120),
      .is_audio = true,
  };
  adapter.AddPacket(CreatePacketToSend(packet_1), packet_1.pacing_info,
                    /*overhead_bytes=*/0u, TimeNow());
  adapter.ProcessSentPacket(SentPacketInfo(packet_1.transport_sequence_number,
                                           packet_1.send_timestamp.ms()));

  // Packet 2: Retransmission of packet 1 without RTX (same SSRC and sequence
  // number)
  PacketTemplate packet_2 = packet_1;
  packet_2.transport_sequence_number = 2;
  packet_2.send_timestamp = Timestamp::Millis(150);
  RtpPacketToSend resend_packet = CreatePacketToSend(packet_2);
  resend_packet.set_packet_type(RtpPacketMediaType::kRetransmission);
  adapter.AddPacket(resend_packet, packet_2.pacing_info,
                    /*overhead_bytes=*/0u, TimeNow());
  adapter.ProcessSentPacket(SentPacketInfo(packet_2.transport_sequence_number,
                                           packet_2.send_timestamp.ms()));

  // Feedback received for the RTP packet
  rtcp::CongestionControlFeedback::PacketInfo packet_info = {
      .ssrc = 1234,
      .sequence_number = 101,
      .arrival_time_offset = TimeDelta::Millis(10),
      .ecn = EcnMarking::kNotEct};
  uint32_t compact_ntp =
      CompactNtp(clock.ConvertTimestampToNtpTime(Timestamp::Millis(160)));
  rtcp::CongestionControlFeedback feedback({packet_info}, compact_ntp);

  std::optional<TransportPacketsFeedback> result =
      adapter.ProcessCongestionControlFeedback(feedback,
                                               Timestamp::Millis(200));
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->packet_feedbacks.size(), 1u);
  EXPECT_EQ(result->packet_feedbacks[0].sent_packet.sequence_number,
            packet_2.transport_sequence_number);
  EXPECT_TRUE(result->packet_feedbacks[0].ambiguous_receive_time);
}

TEST(TransportFeedbackAdapterTest,
     AmbiguousReceiveTimeForRetransmissionWhenOriginalAlreadyAcked) {
  SimulatedClock clock(Timestamp::Millis(100));
  TransportFeedbackAdapter adapter;

  // Packet 1: Original audio packet.
  PacketTemplate packet_1 = {
      .ssrc = 1234,
      .transport_sequence_number = 1,
      .rtp_sequence_number = 101,
      .send_timestamp = clock.CurrentTime(),
      .receive_timestamp = clock.CurrentTime() + TimeDelta::Millis(20),
      .is_audio = true,
  };
  adapter.AddPacket(CreatePacketToSend(packet_1), packet_1.pacing_info,
                    /*overhead_bytes=*/0u, clock.CurrentTime());
  adapter.ProcessSentPacket(SentPacketInfo(packet_1.transport_sequence_number,
                                           packet_1.send_timestamp.ms()));

  // Feedback received for packet 1.
  clock.AdvanceTime(TimeDelta::Millis(30));
  rtcp::CongestionControlFeedback::PacketInfo packet_info_1 = {
      .ssrc = 1234,
      .sequence_number = 101,
      .arrival_time_offset = TimeDelta::Millis(10),
      .ecn = EcnMarking::kNotEct};
  uint32_t compact_ntp_1 =
      CompactNtp(clock.ConvertTimestampToNtpTime(clock.CurrentTime()));
  rtcp::CongestionControlFeedback feedback_1({packet_info_1}, compact_ntp_1);
  std::optional<TransportPacketsFeedback> result_1 =
      adapter.ProcessCongestionControlFeedback(feedback_1, clock.CurrentTime());
  ASSERT_TRUE(result_1.has_value());
  EXPECT_FALSE(result_1->packet_feedbacks[0].ambiguous_receive_time);

  // 1ms later, a queued/spurious retransmission of packet 1 without RTX is
  // sent.
  clock.AdvanceTime(TimeDelta::Millis(1));
  PacketTemplate packet_2 = packet_1;
  packet_2.transport_sequence_number = 2;
  packet_2.send_timestamp = clock.CurrentTime();
  RtpPacketToSend resend_packet = CreatePacketToSend(packet_2);
  resend_packet.set_packet_type(RtpPacketMediaType::kRetransmission);
  resend_packet.set_original_ssrc(1234);
  adapter.AddPacket(resend_packet, packet_2.pacing_info,
                    /*overhead_bytes=*/0u, clock.CurrentTime());
  adapter.ProcessSentPacket(SentPacketInfo(packet_2.transport_sequence_number,
                                           packet_2.send_timestamp.ms()));

  // Feedback received for the retransmission.
  clock.AdvanceTime(TimeDelta::Millis(30));
  rtcp::CongestionControlFeedback::PacketInfo packet_info_2 = {
      .ssrc = 1234,
      .sequence_number = 101,
      .arrival_time_offset = TimeDelta::Millis(10),
      .ecn = EcnMarking::kNotEct};
  uint32_t compact_ntp_2 =
      CompactNtp(clock.ConvertTimestampToNtpTime(clock.CurrentTime()));
  rtcp::CongestionControlFeedback feedback_2({packet_info_2}, compact_ntp_2);
  std::optional<TransportPacketsFeedback> result_2 =
      adapter.ProcessCongestionControlFeedback(feedback_2, clock.CurrentTime());
  ASSERT_TRUE(result_2.has_value());
  ASSERT_EQ(result_2->packet_feedbacks.size(), 1u);
  EXPECT_TRUE(result_2->packet_feedbacks[0].ambiguous_receive_time);
}

TEST(TransportFeedbackAdapterTest, VideoRtxIsNotAmbiguous) {
  SimulatedClock clock(Timestamp::Millis(100));
  TransportFeedbackAdapter adapter;

  // Video packet
  PacketTemplate packet_1 = {
      .ssrc = 1234,
      .transport_sequence_number = 1,
      .rtp_sequence_number = 101,
      .send_timestamp = Timestamp::Millis(100),
      .receive_timestamp = Timestamp::Millis(120),
      .is_audio = false,
  };
  adapter.AddPacket(CreatePacketToSend(packet_1), packet_1.pacing_info,
                    /*overhead_bytes=*/0u, TimeNow());
  adapter.ProcessSentPacket(SentPacketInfo(packet_1.transport_sequence_number,
                                           packet_1.send_timestamp.ms()));

  // RTX packet sent on RTX SSRC 5678 with sequence number 501
  PacketTemplate rtx_template = {
      .ssrc = 5678,
      .transport_sequence_number = 2,
      .rtp_sequence_number = 501,
      .send_timestamp = Timestamp::Millis(150),
      .receive_timestamp = Timestamp::Millis(170),
      .is_audio = false,
  };
  RtpPacketToSend rtx_packet = CreatePacketToSend(rtx_template);
  rtx_packet.set_packet_type(RtpPacketMediaType::kRetransmission);
  rtx_packet.set_original_ssrc(1234);
  rtx_packet.set_retransmitted_sequence_number(101);
  adapter.AddPacket(rtx_packet, rtx_template.pacing_info,
                    /*overhead_bytes=*/0u, TimeNow());
  adapter.ProcessSentPacket(
      SentPacketInfo(rtx_template.transport_sequence_number,
                     rtx_template.send_timestamp.ms()));

  // Feedback received for RTX packet on RTX SSRC
  rtcp::CongestionControlFeedback::PacketInfo rtx_feedback_info = {
      .ssrc = 5678,
      .sequence_number = 501,
      .arrival_time_offset = TimeDelta::Millis(10),
      .ecn = EcnMarking::kNotEct};
  uint32_t compact_ntp =
      CompactNtp(clock.ConvertTimestampToNtpTime(Timestamp::Millis(180)));
  rtcp::CongestionControlFeedback feedback({rtx_feedback_info}, compact_ntp);

  std::optional<TransportPacketsFeedback> result =
      adapter.ProcessCongestionControlFeedback(feedback,
                                               Timestamp::Millis(200));
  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->packet_feedbacks.size(), 1u);
  EXPECT_FALSE(result->packet_feedbacks[0].ambiguous_receive_time);
}

TEST_P(TransportFeedbackAdapterTest,
       UnchangedResendKeepsOriginalSendTimeAndIsNotReportedRecovered) {
  TransportFeedbackAdapter adapter;
  std::vector<PacketTemplate> packets = CreatePacketTemplates(
      /*number_of_ssrcs=*/1, /*packets_per_ssrc=*/4,
      /*first_transport_sequence_number=*/1);
  packets[1].receive_timestamp = Timestamp::MinusInfinity();  // Lost.
  std::span<const PacketTemplate> initial_packets = std::span(packets).first(3);
  for (const PacketTemplate& packet : initial_packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead_bytes=*/0u, packet.send_timestamp);
    ASSERT_TRUE(
        adapter
            .ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                              packet.send_timestamp.ms()))
            .has_value());
  }
  ASSERT_TRUE(
      CreateAndProcessFeedback(initial_packets, adapter, Timestamp::Millis(250))
          .has_value());

  // Resend lost packet 2 using the same transport and RTP sequence numbers.
  PacketTemplate resend = packets[1];
  resend.send_timestamp = packets[2].send_timestamp + TimeDelta::Millis(40);
  resend.receive_timestamp =
      packets[2].receive_timestamp + TimeDelta::Millis(40);
  RtpPacketToSend resend_packet = CreatePacketToSend(resend);
  resend_packet.set_packet_type(RtpPacketMediaType::kRetransmission);
  resend_packet.set_original_ssrc(resend.ssrc);
  adapter.AddPacket(resend_packet, resend.pacing_info,
                    /*overhead_bytes=*/0u, resend.send_timestamp);
  EXPECT_FALSE(
      adapter
          .ProcessSentPacket(SentPacketInfo(resend.transport_sequence_number,
                                            resend.send_timestamp.ms()))
          .has_value());

  PacketTemplate next = packets[3];
  next.send_timestamp = resend.send_timestamp + TimeDelta::Millis(10);
  next.receive_timestamp = resend.receive_timestamp + TimeDelta::Millis(10);
  adapter.AddPacket(CreatePacketToSend(next), next.pacing_info,
                    /*overhead_bytes=*/0u, next.send_timestamp);
  std::optional<SentPacket> sent_next = adapter.ProcessSentPacket(
      SentPacketInfo(next.transport_sequence_number, next.send_timestamp.ms()));
  ASSERT_TRUE(sent_next.has_value());
  EXPECT_EQ(sent_next->sequence_number, next.transport_sequence_number);

  std::optional<TransportPacketsFeedback> result = CreateAndProcessFeedback(
      {{resend, next}}, adapter, Timestamp::Millis(300));
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->data_in_flight, DataSize::Zero());
  ASSERT_THAT(result->packet_feedbacks, SizeIs(2));

  const PacketResult& resend_fb = result->packet_feedbacks[0];
  EXPECT_TRUE(resend_fb.IsReceived());
  EXPECT_TRUE(resend_fb.ambiguous_receive_time);
  EXPECT_EQ(resend_fb.sent_packet.send_time, packets[1].send_timestamp);
  EXPECT_FALSE(resend_fb.reported_recovered_for_the_first_time);

  const PacketResult& next_fb = result->packet_feedbacks[1];
  EXPECT_TRUE(next_fb.IsReceived());
  EXPECT_FALSE(next_fb.ambiguous_receive_time);
  EXPECT_EQ(next_fb.sent_packet.send_time, next.send_timestamp);
}

TEST_P(TransportFeedbackAdapterTest,
       ResendOfAlreadyAckedPacketIsNotDoubleReported) {
  TransportFeedbackAdapter adapter;
  PacketTemplate packet = CreatePacketTemplates(
      /*number_of_ssrcs=*/1, /*packets_per_ssrc=*/1,
      /*first_transport_sequence_number=*/1)[0];
  adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                    /*overhead_bytes=*/0u, packet.send_timestamp);
  ASSERT_TRUE(
      adapter
          .ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                            packet.send_timestamp.ms()))
          .has_value());
  ASSERT_TRUE(
      CreateAndProcessFeedback({{packet}}, adapter, Timestamp::Millis(250))
          .has_value());

  // Packet 1 was erased from history when acknowledged above. A subsequent
  // non-RTX resend reusing the same transport and RTP sequence numbers must
  // not be re-inserted into history or reported a second time.
  PacketTemplate resend = packet;
  resend.send_timestamp = packet.send_timestamp + TimeDelta::Millis(60);
  resend.receive_timestamp = packet.receive_timestamp + TimeDelta::Millis(60);
  RtpPacketToSend resend_packet = CreatePacketToSend(resend);
  resend_packet.set_packet_type(RtpPacketMediaType::kRetransmission);
  resend_packet.set_original_ssrc(resend.ssrc);
  adapter.AddPacket(resend_packet, resend.pacing_info,
                    /*overhead_bytes=*/0u, resend.send_timestamp);
  EXPECT_FALSE(
      adapter
          .ProcessSentPacket(SentPacketInfo(resend.transport_sequence_number,
                                            resend.send_timestamp.ms()))
          .has_value());
  EXPECT_FALSE(
      CreateAndProcessFeedback({{resend}}, adapter, Timestamp::Millis(300))
          .has_value());
}

TEST_P(TransportFeedbackAdapterTest,
       OldResendDoesNotRewindSequenceNumberUnwrapper) {
  TransportFeedbackAdapter adapter;
  std::vector<PacketTemplate> packets = {
      {.transport_sequence_number = 1,
       .rtp_sequence_number = 100,
       .send_timestamp = Timestamp::Millis(100)},
      {.transport_sequence_number = 20000,
       .rtp_sequence_number = 200,
       .send_timestamp = Timestamp::Millis(110)},
      {.transport_sequence_number = 32000,
       .rtp_sequence_number = 300,
       .send_timestamp = Timestamp::Millis(120)},
  };
  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead_bytes=*/0u, packet.send_timestamp);
    ASSERT_TRUE(
        adapter
            .ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                              packet.send_timestamp.ms()))
            .has_value());
  }

  // Resend packet 1 (far behind 32000) and receive feedback for it.
  PacketTemplate resend = packets[0];
  resend.send_timestamp = Timestamp::Millis(130);
  resend.receive_timestamp = Timestamp::Millis(140);
  RtpPacketToSend resend_packet = CreatePacketToSend(resend);
  resend_packet.set_packet_type(RtpPacketMediaType::kRetransmission);
  resend_packet.set_original_ssrc(resend.ssrc);
  adapter.AddPacket(resend_packet, resend.pacing_info,
                    /*overhead_bytes=*/0u, resend.send_timestamp);
  EXPECT_FALSE(
      adapter
          .ProcessSentPacket(SentPacketInfo(resend.transport_sequence_number,
                                            resend.send_timestamp.ms()))
          .has_value());
  std::optional<TransportPacketsFeedback> resend_feedback =
      CreateAndProcessFeedback({{resend}}, adapter, Timestamp::Millis(145));
  ASSERT_TRUE(resend_feedback.has_value());
  ASSERT_THAT(resend_feedback->packet_feedbacks, SizeIs(1));
  EXPECT_EQ(resend_feedback->packet_feedbacks[0].sent_packet.sequence_number,
            1);
  EXPECT_TRUE(resend_feedback->packet_feedbacks[0].ambiguous_receive_time);

  // Sequence number 35000 (> 32768 ahead of 1, 3000 ahead of 32000) must unwrap
  // forward to 35000 rather than wrapping backwards.
  PacketTemplate next = {.transport_sequence_number = 35000,
                         .rtp_sequence_number = 400,
                         .send_timestamp = Timestamp::Millis(150)};
  adapter.AddPacket(CreatePacketToSend(next), next.pacing_info,
                    /*overhead_bytes=*/0u, next.send_timestamp);
  std::optional<SentPacket> sent_next = adapter.ProcessSentPacket(
      SentPacketInfo(next.transport_sequence_number, next.send_timestamp.ms()));
  ASSERT_TRUE(sent_next.has_value());
  EXPECT_EQ(sent_next->sequence_number, 35000);
}

TEST(TransportFeedbackAdapterTest,
     VeryOldResendAndFutureTwccFeedbackDoNotCorruptState) {
  TransportFeedbackAdapter adapter;
  std::vector<PacketTemplate> packets = {
      {.transport_sequence_number = 1,
       .rtp_sequence_number = 100,
       .packet_size = DataSize::Bytes(500),
       .send_timestamp = Timestamp::Millis(100)},
      {.transport_sequence_number = 20000,
       .rtp_sequence_number = 200,
       .packet_size = DataSize::Bytes(500),
       .send_timestamp = Timestamp::Millis(110)},
      {.transport_sequence_number = 33000,
       .rtp_sequence_number = 300,
       .packet_size = DataSize::Bytes(500),
       .send_timestamp = Timestamp::Millis(120)},
  };
  for (const PacketTemplate& packet : packets) {
    adapter.AddPacket(CreatePacketToSend(packet), packet.pacing_info,
                      /*overhead_bytes=*/0u, packet.send_timestamp);
    ASSERT_TRUE(
        adapter
            .ProcessSentPacket(SentPacketInfo(packet.transport_sequence_number,
                                              packet.send_timestamp.ms()))
            .has_value());
  }
  EXPECT_EQ(adapter.GetOutstandingData(), DataSize::Bytes(1500));

  // Resend packet 1 (> 32,767 packets behind 33000). AddPacket compares the
  // full 64-bit transport sequence number (1 <= 33000), so it must not advance
  // `seq_num_unwrapper_` or `highest_added_seq_num_`.
  PacketTemplate resend = packets[0];
  resend.send_timestamp = Timestamp::Millis(130);
  resend.receive_timestamp = Timestamp::Millis(140);
  RtpPacketToSend resend_packet = CreatePacketToSend(resend);
  resend_packet.set_packet_type(RtpPacketMediaType::kRetransmission);
  resend_packet.set_original_ssrc(resend.ssrc);
  adapter.AddPacket(resend_packet, resend.pacing_info,
                    /*overhead_bytes=*/0u, resend.send_timestamp);

  // TWCC feedback for seq 1 unwraps forward to 65537 (> 33000) and must be
  // ignored without wiping `data_in_flight` or jumping `last_ack_seq_num_`.
  EXPECT_FALSE(adapter
                   .ProcessTransportFeedback(
                       BuildRtcpTransportFeedbackPacket({{resend}}),
                       Timestamp::Millis(145))
                   .has_value());
  EXPECT_EQ(adapter.GetOutstandingData(), DataSize::Bytes(1500));

  PacketTemplate next = {.transport_sequence_number = 33001,
                         .rtp_sequence_number = 301,
                         .packet_size = DataSize::Bytes(500),
                         .send_timestamp = Timestamp::Millis(150)};
  adapter.AddPacket(CreatePacketToSend(next), next.pacing_info,
                    /*overhead_bytes=*/0u, next.send_timestamp);
  std::optional<SentPacket> sent_next = adapter.ProcessSentPacket(
      SentPacketInfo(next.transport_sequence_number, next.send_timestamp.ms()));
  ASSERT_TRUE(sent_next.has_value());
  EXPECT_EQ(sent_next->sequence_number, 33001);
  EXPECT_EQ(sent_next->data_in_flight, DataSize::Bytes(2000));
}

}  // namespace webrtc
