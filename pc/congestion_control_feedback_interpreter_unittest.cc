/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */
#include "pc/congestion_control_feedback_interpreter.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "api/transport/ecn_marking.h"
#include "api/transport/network_types.h"
#include "api/units/data_size.h"
#include "api/units/time_delta.h"
#include "api/units/timestamp.h"
#include "pc/congestion_control_feedback_block.h"
#include "pc/congestion_control_feedback_report.h"
#include "test/gmock.h"
#include "test/gtest.h"

namespace webrtc {
namespace {

using ::testing::ElementsAre;
using ::testing::SizeIs;

constexpr Timestamp kSendTime = Timestamp::Seconds(1000);
// Long enough that arrival time offsets are not clamped.
constexpr TimeDelta kFeedbackDelay = TimeDelta::Millis(100);
constexpr Timestamp kFeedbackTime = kSendTime + kFeedbackDelay;
constexpr TimeDelta kArrivalTimeOffset = TimeDelta::Millis(20);
constexpr DataSize kPacketSize = DataSize::Bytes(1200);
constexpr uint32_t kReportTimestamp = 0xAABBCCDD;
// Compact NTP time counts in units of 1/65536 s.
constexpr uint32_t kCompactNtpSecond = 65536;

CongestionControlFeedbackBlock Received(
    TimeDelta arrival_time_offset = kArrivalTimeOffset,
    EcnMarking ecn = EcnMarking::kNotEct) {
  return {
      .received = true, .ecn = ecn, .arrival_time_offset = arrival_time_offset};
}

CongestionControlFeedbackBlock Lost() {
  return {.received = false};
}

CongestionControlFeedbackReport MakeReport(
    uint16_t begin_seq,
    std::vector<CongestionControlFeedbackBlock> blocks,
    uint32_t report_timestamp = kReportTimestamp) {
  return {.report_timestamp = report_timestamp,
          .begin_seq = begin_seq,
          .blocks = std::move(blocks)};
}

MATCHER_P(IsReceived, sequence_number, "") {
  return arg.sent_packet.sequence_number == sequence_number && arg.IsReceived();
}

MATCHER_P(IsLost, sequence_number, "") {
  return arg.sent_packet.sequence_number == sequence_number &&
         !arg.IsReceived();
}

TEST(CongestionControlFeedbackInterpreterTest, ReportsReceivedPacket) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(7, kPacketSize, kSendTime);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(MakeReport(7, {Received()}),
                                     kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  EXPECT_EQ(feedback->feedback_time, kFeedbackTime);
  ASSERT_THAT(feedback->packet_feedbacks, SizeIs(1));
  const PacketResult& result = feedback->packet_feedbacks.front();
  EXPECT_EQ(result.sent_packet.sequence_number, 7);
  EXPECT_EQ(result.sent_packet.send_time, kSendTime);
  EXPECT_EQ(result.sent_packet.size, kPacketSize);
  EXPECT_EQ(result.arrival_time_offset, kArrivalTimeOffset);
  EXPECT_EQ(result.receive_time, kFeedbackTime - kArrivalTimeOffset);
  EXPECT_FALSE(result.ambiguous_receive_time);
  EXPECT_FALSE(result.reported_recovered_for_the_first_time);
}

TEST(CongestionControlFeedbackInterpreterTest, ReportsLostPacket) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(MakeReport(0, {Lost()}), kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, ElementsAre(IsLost(0)));
  EXPECT_TRUE(
      feedback->packet_feedbacks.front().reported_lost_for_the_first_time);
}

TEST(CongestionControlFeedbackInterpreterTest, ReportsRepeatedLoss) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);
  interpreter.OnFeedbackReceived(MakeReport(0, {Lost()}), kFeedbackTime);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(MakeReport(0, {Lost()}), kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, ElementsAre(IsLost(0)));
  EXPECT_FALSE(
      feedback->packet_feedbacks.front().reported_lost_for_the_first_time);
}

TEST(CongestionControlFeedbackInterpreterTest, ReportsRecoveryAfterLoss) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);
  interpreter.OnFeedbackReceived(MakeReport(0, {Lost()}), kFeedbackTime);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(MakeReport(0, {Received()}),
                                     kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, ElementsAre(IsReceived(0)));
  EXPECT_TRUE(
      feedback->packet_feedbacks.front().reported_recovered_for_the_first_time);
}

TEST(CongestionControlFeedbackInterpreterTest,
     IgnoresLaterReportsOnReceivedPacket) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);
  interpreter.OnFeedbackReceived(MakeReport(0, {Received()}), kFeedbackTime);

  EXPECT_EQ(
      interpreter.OnFeedbackReceived(MakeReport(0, {Lost()}), kFeedbackTime),
      std::nullopt);
}

TEST(CongestionControlFeedbackInterpreterTest, IgnoresPacketsNotSent) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(MakeReport(0, {Received(), Lost()}),
                                     kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  EXPECT_THAT(feedback->packet_feedbacks, ElementsAre(IsReceived(0)));
}

TEST(CongestionControlFeedbackInterpreterTest,
     ReturnsNothingForReportCoveringNoPacketSent) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);

  // A keep-alive, then a report on packets not sent yet.
  EXPECT_EQ(interpreter.OnFeedbackReceived(MakeReport(0, {}), kFeedbackTime),
            std::nullopt);
  EXPECT_EQ(interpreter.OnFeedbackReceived(MakeReport(1000, {Received()}),
                                           kFeedbackTime),
            std::nullopt);

  // Neither report changed what is remembered.
  interpreter.OnPacketSent(1, kPacketSize, kSendTime);
  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(MakeReport(0, {Received(), Lost()}),
                                     kFeedbackTime);
  ASSERT_TRUE(feedback.has_value());
  EXPECT_THAT(feedback->packet_feedbacks,
              ElementsAre(IsReceived(0), IsLost(1)));
  EXPECT_EQ(feedback->data_in_flight, DataSize::Zero());
}

TEST(CongestionControlFeedbackInterpreterTest,
     SentinelArrivalTimeOffsetsAreAmbiguous) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);
  interpreter.OnPacketSent(1, kPacketSize, kSendTime);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(0, {Received(TimeDelta::PlusInfinity()),
                         Received(TimeDelta::MinusInfinity())}),
          kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks,
              ElementsAre(IsReceived(0), IsReceived(1)));
  for (const PacketResult& result : feedback->packet_feedbacks) {
    EXPECT_TRUE(result.ambiguous_receive_time);
    EXPECT_EQ(result.arrival_time_offset, std::nullopt);
  }
}

TEST(CongestionControlFeedbackInterpreterTest,
     NegativeArrivalTimeOffsetIsAmbiguous) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(0, {Received(TimeDelta::Millis(-5))}), kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, ElementsAre(IsReceived(0)));
  const PacketResult& result = feedback->packet_feedbacks.front();
  EXPECT_TRUE(result.ambiguous_receive_time);
  EXPECT_EQ(result.arrival_time_offset, std::nullopt);
  EXPECT_EQ(result.receive_time, kFeedbackTime);
}

TEST(CongestionControlFeedbackInterpreterTest, ForwardsEcnMarking) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(0, {Received(kArrivalTimeOffset, EcnMarking::kCe)}),
          kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, SizeIs(1));
  EXPECT_EQ(feedback->packet_feedbacks.front().ecn, EcnMarking::kCe);
}

TEST(CongestionControlFeedbackInterpreterTest, IgnoresEcnMarkingOfLostPacket) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(0, {{.received = false, .ecn = EcnMarking::kCe}}),
          kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, ElementsAre(IsLost(0)));
  EXPECT_EQ(feedback->packet_feedbacks.front().ecn, EcnMarking::kNotEct);
}

TEST(CongestionControlFeedbackInterpreterTest, FollowsSequenceNumberWrap) {
  CongestionControlFeedbackInterpreter interpreter;
  for (uint16_t seq : {65534, 65535, 0, 1}) {
    interpreter.OnPacketSent(seq, kPacketSize, kSendTime);
  }

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(65534, {Received(), Lost(), Received(), Lost()}),
          kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  EXPECT_THAT(feedback->packet_feedbacks,
              ElementsAre(IsReceived(65534), IsLost(65535), IsReceived(65536),
                          IsLost(65537)));
}

TEST(CongestionControlFeedbackInterpreterTest, BoundsHistoryByPacketCount) {
  CongestionControlFeedbackInterpreter interpreter;
  for (size_t seq = 0;
       seq <= CongestionControlFeedbackInterpreter::kMaxHistoryPackets; ++seq) {
    interpreter.OnPacketSent(static_cast<uint16_t>(seq), kPacketSize,
                             kSendTime);
  }

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(MakeReport(0, {Received(), Received()}),
                                     kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  EXPECT_THAT(feedback->packet_feedbacks, ElementsAre(IsReceived(1)));
}

TEST(CongestionControlFeedbackInterpreterTest,
     BoundsHistoryBySequenceNumberSpan) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);
  interpreter.OnFeedbackReceived(MakeReport(0, {Lost()}), kFeedbackTime);
  // Only the lost packet stays remembered while these are sent and received.
  for (size_t seq = 1;
       seq <= CongestionControlFeedbackInterpreter::kMaxHistoryPackets; ++seq) {
    interpreter.OnPacketSent(static_cast<uint16_t>(seq), kPacketSize,
                             kSendTime);
    interpreter.OnFeedbackReceived(
        MakeReport(static_cast<uint16_t>(seq), {Received()}), kFeedbackTime);
  }

  EXPECT_EQ(interpreter.OnFeedbackReceived(MakeReport(0, {Received()}),
                                           kFeedbackTime),
            std::nullopt);
}

TEST(CongestionControlFeedbackInterpreterTest, BoundsHistoryByAge) {
  CongestionControlFeedbackInterpreter interpreter;
  const Timestamp late_send_time =
      kSendTime + CongestionControlFeedbackInterpreter::kMaxHistoryAge +
      TimeDelta::Millis(1);
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);
  interpreter.OnPacketSent(1, kPacketSize, late_send_time);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(MakeReport(0, {Received(), Received()}),
                                     late_send_time + kFeedbackDelay);

  ASSERT_TRUE(feedback.has_value());
  EXPECT_THAT(feedback->packet_feedbacks, ElementsAre(IsReceived(1)));
  // The forgotten packet is no longer in flight either.
  EXPECT_EQ(feedback->data_in_flight, DataSize::Zero());
}

TEST(CongestionControlFeedbackInterpreterTest, TracksDataInFlight) {
  CongestionControlFeedbackInterpreter interpreter;
  for (uint16_t seq : {0, 1, 2}) {
    interpreter.OnPacketSent(seq, kPacketSize, kSendTime);
  }

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(MakeReport(0, {Received(), Lost()}),
                                     kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  EXPECT_EQ(feedback->data_in_flight, kPacketSize);
}

TEST(CongestionControlFeedbackInterpreterTest,
     ReportTakesEarlierPacketsOutOfFlight) {
  CongestionControlFeedbackInterpreter interpreter;
  for (uint16_t seq : {0, 1, 2}) {
    interpreter.OnPacketSent(seq, kPacketSize, kSendTime);
  }

  // As if the report on packet 0 was lost.
  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(MakeReport(1, {Received()}),
                                     kFeedbackTime);
  ASSERT_TRUE(feedback.has_value());
  EXPECT_EQ(feedback->data_in_flight, kPacketSize);

  // A late report on packet 0 does not take it out of flight again.
  feedback = interpreter.OnFeedbackReceived(MakeReport(0, {Received()}),
                                            kFeedbackTime);
  ASSERT_TRUE(feedback.has_value());
  EXPECT_EQ(feedback->data_in_flight, kPacketSize);
}

TEST(CongestionControlFeedbackInterpreterTest,
     ReceiveTimesFollowTheReportTimestamps) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);
  interpreter.OnPacketSent(1, kPacketSize, kSendTime);
  interpreter.OnFeedbackReceived(MakeReport(0, {Received()}), kFeedbackTime);

  // The second report is 250 ms later on the peer's clock, but arrives 350 ms
  // later.
  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(1, {Received()}, kReportTimestamp + kCompactNtpSecond / 4),
          kFeedbackTime + TimeDelta::Millis(350));

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, SizeIs(1));
  EXPECT_EQ(feedback->packet_feedbacks.front().receive_time,
            kFeedbackTime + TimeDelta::Millis(250) - kArrivalTimeOffset);
}

TEST(CongestionControlFeedbackInterpreterTest,
     FollowsReportTimestampsGoingBackSlightly) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);
  interpreter.OnPacketSent(1, kPacketSize, kSendTime);
  interpreter.OnFeedbackReceived(MakeReport(0, {Received()}), kFeedbackTime);

  // A report sent 250 ms before the first, but reordered after it.
  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(1, {Received()}, kReportTimestamp - kCompactNtpSecond / 4),
          kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, SizeIs(1));
  EXPECT_EQ(feedback->packet_feedbacks.front().receive_time,
            kFeedbackTime - TimeDelta::Millis(250) - kArrivalTimeOffset);
}

TEST(CongestionControlFeedbackInterpreterTest,
     RestartsReceiveTimesWhenReportTimestampsJumpBack) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);
  interpreter.OnPacketSent(1, kPacketSize, kSendTime);
  interpreter.OnFeedbackReceived(MakeReport(0, {Received()}), kFeedbackTime);

  // The peer's clock jumped back by 10 s.
  const Timestamp feedback_time = kFeedbackTime + TimeDelta::Millis(50);
  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(1, {Received()},
                     kReportTimestamp - 10 * kCompactNtpSecond),
          feedback_time);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, SizeIs(1));
  EXPECT_EQ(feedback->packet_feedbacks.front().receive_time,
            feedback_time - kArrivalTimeOffset);
}

TEST(CongestionControlFeedbackInterpreterTest,
     RestartsReceiveTimesWhenTheyWouldGoNegative) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, Timestamp::Zero());
  interpreter.OnPacketSent(1, kPacketSize, Timestamp::Zero());
  interpreter.OnFeedbackReceived(MakeReport(0, {Received()}),
                                 Timestamp::Millis(100));

  // 250 ms before the first report is before the local clock started.
  const Timestamp feedback_time = Timestamp::Millis(150);
  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(1, {Received()}, kReportTimestamp - kCompactNtpSecond / 4),
          feedback_time);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, SizeIs(1));
  EXPECT_EQ(feedback->packet_feedbacks.front().receive_time,
            feedback_time - kArrivalTimeOffset);
}

TEST(CongestionControlFeedbackInterpreterTest,
     ReceiveTimeThatWouldBeNegativeIsAmbiguous) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, Timestamp::Zero());
  interpreter.OnPacketSent(1, kPacketSize, Timestamp::Zero());
  interpreter.OnFeedbackReceived(MakeReport(0, {Received()}),
                                 Timestamp::Millis(300));

  // The report maps to 50 ms, 250 ms before the first one, and says that the
  // packet arrived 100 ms before that.
  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(1, {Received(TimeDelta::Millis(100))},
                     kReportTimestamp - kCompactNtpSecond / 4),
          Timestamp::Millis(310));

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, SizeIs(1));
  const PacketResult& result = feedback->packet_feedbacks.front();
  EXPECT_TRUE(result.ambiguous_receive_time);
  EXPECT_EQ(result.receive_time, Timestamp::Millis(50));
}

TEST(CongestionControlFeedbackInterpreterTest,
     ClampsArrivalTimeOffsetToTheRoundTrip) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);

  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(0, {Received(TimeDelta::Seconds(1))}), kFeedbackTime);

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, SizeIs(1));
  EXPECT_EQ(feedback->packet_feedbacks.front().arrival_time_offset,
            kFeedbackDelay);
}

TEST(CongestionControlFeedbackInterpreterTest,
     DerivesRoundTripAndQueueingDelay) {
  CongestionControlFeedbackInterpreter interpreter;
  interpreter.OnPacketSent(0, kPacketSize, kSendTime);
  interpreter.OnPacketSent(1, kPacketSize, kSendTime + TimeDelta::Millis(10));

  // One way delays of 5 and 25 ms, reported 10 ms after the last arrival and
  // received 5 ms later.
  std::optional<TransportPacketsFeedback> feedback =
      interpreter.OnFeedbackReceived(
          MakeReport(0, {Received(TimeDelta::Millis(40)),
                         Received(TimeDelta::Millis(10))}),
          kSendTime + TimeDelta::Millis(50));

  ASSERT_TRUE(feedback.has_value());
  ASSERT_THAT(feedback->packet_feedbacks, SizeIs(2));
  const PacketResult& first = feedback->packet_feedbacks.front();
  const PacketResult& second = feedback->packet_feedbacks.back();
  // The second packet queued 20 ms longer.
  EXPECT_EQ((second.receive_time - second.sent_packet.send_time) -
                (first.receive_time - first.sent_packet.send_time),
            TimeDelta::Millis(20));
  // 25 ms there and 5 ms back.
  EXPECT_EQ(feedback->feedback_time - second.sent_packet.send_time -
                *second.arrival_time_offset,
            TimeDelta::Millis(30));
}

}  // namespace
}  // namespace webrtc
