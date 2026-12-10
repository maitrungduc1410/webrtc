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

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>

#include "api/transport/network_types.h"
#include "api/units/data_size.h"
#include "api/units/time_delta.h"
#include "api/units/timestamp.h"
#include "modules/rtp_rtcp/source/ntp_time_util.h"
#include "pc/congestion_control_feedback_block.h"
#include "pc/congestion_control_feedback_report.h"
#include "rtc_base/checks.h"
#include "rtc_base/logging.h"

namespace webrtc {
namespace {

// A report timestamp this far behind the previous one means that the peer's
// clock jumped, not that reports were reordered.
constexpr TimeDelta kMaxReportTimestampRegression = TimeDelta::Seconds(5);

}  // namespace

void CongestionControlFeedbackInterpreter::OnPacketSent(uint16_t transport_seq,
                                                        DataSize size,
                                                        Timestamp send_time) {
  RTC_CHECK(send_time.IsFinite());
  const int64_t sequence_number = unwrapper_.Unwrap(transport_seq);
  // Packets sent out of order would break the data in flight accounting.
  RTC_CHECK_GT(sequence_number, last_acked_sequence_number_);
  RTC_CHECK(history_.empty() || sequence_number > history_.rbegin()->first);
  history_.emplace_hint(history_.end(), sequence_number,
                        SentPacketRecord{.send_time = send_time, .size = size});
  data_in_flight_ += size;

  while (!history_.empty() &&
         (sequence_number - history_.begin()->first >=
              static_cast<int64_t>(kMaxHistoryPackets) ||
          send_time - history_.begin()->second.send_time > kMaxHistoryAge)) {
    if (history_.begin()->first > last_acked_sequence_number_) {
      data_in_flight_ -= history_.begin()->second.size;
    }
    history_.erase(history_.begin());
  }
}

std::optional<TransportPacketsFeedback>
CongestionControlFeedbackInterpreter::OnFeedbackReceived(
    const CongestionControlFeedbackReport& report,
    Timestamp receive_time) {
  RTC_CHECK(receive_time.IsFinite());
  UpdateReportTimeOrigin(report.report_timestamp, receive_time);

  TransportPacketsFeedback feedback;
  feedback.feedback_time = receive_time;
  // Peek, as the unwrapper follows the packets sent, not the reports.
  int64_t sequence_number = unwrapper_.PeekUnwrap(report.begin_seq);
  for (const CongestionControlFeedbackBlock& block : report.blocks) {
    const auto it = history_.find(sequence_number);
    ++sequence_number;
    if (it == history_.end()) {
      // Never sent, reported as received before, or forgotten.
      continue;
    }
    if (it->first > last_acked_sequence_number_) {
      // Packets sent before this one have left the network too, even if the
      // report on them was lost.
      for (auto acked = history_.upper_bound(last_acked_sequence_number_);
           acked != std::next(it); ++acked) {
        data_in_flight_ -= acked->second.size;
      }
      last_acked_sequence_number_ = it->first;
    }

    SentPacketRecord& record = it->second;
    PacketResult& result = feedback.packet_feedbacks.emplace_back();
    result.sent_packet.sequence_number = it->first;
    result.sent_packet.send_time = record.send_time;
    result.sent_packet.size = record.size;
    if (block.received) {
      result.ecn = block.ecn;
      if (block.arrival_time_offset.IsFinite() &&
          block.arrival_time_offset >= TimeDelta::Zero()) {
        // The peer cannot have held the packet for longer than a round trip.
        result.arrival_time_offset = std::min(
            block.arrival_time_offset,
            std::max(receive_time - record.send_time, TimeDelta::Zero()));
      }
      if (result.arrival_time_offset.has_value() &&
          report_time_origin_ - *result.arrival_time_offset >=
              Timestamp::Zero()) {
        result.receive_time = report_time_origin_ - *result.arrival_time_offset;
      } else {
        // Received, but the peer cannot say when, or says it was before the
        // local clock started.
        result.receive_time = report_time_origin_;
        result.ambiguous_receive_time = true;
      }
      result.reported_recovered_for_the_first_time = record.reported_lost;
      history_.erase(it);
    } else {
      result.reported_lost_for_the_first_time = !record.reported_lost;
      record.reported_lost = true;
    }
  }

  if (feedback.packet_feedbacks.empty()) {
    return std::nullopt;
  }
  feedback.data_in_flight = data_in_flight_;
  return feedback;
}

void CongestionControlFeedbackInterpreter::UpdateReportTimeOrigin(
    uint32_t report_timestamp,
    Timestamp receive_time) {
  const std::optional<uint32_t> last_report_timestamp =
      std::exchange(last_report_timestamp_, report_timestamp);
  if (last_report_timestamp.has_value()) {
    const TimeDelta elapsed = CompactNtpIntervalToTimeDelta(
        report_timestamp - *last_report_timestamp);
    // Negative times are invalid, so restart rather than go below zero.
    if (elapsed >= -kMaxReportTimestampRegression &&
        report_time_origin_ + elapsed >= Timestamp::Zero()) {
      report_time_origin_ += elapsed;
      return;
    }
    RTC_LOG(LS_WARNING) << "Restarting the feedback time origin, as the report "
                           "timestamp went back by "
                        << -elapsed;
  }
  report_time_origin_ = receive_time;
}

}  // namespace webrtc
