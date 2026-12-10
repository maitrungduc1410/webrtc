/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */
#ifndef PC_CONGESTION_CONTROL_FEEDBACK_INTERPRETER_H_
#define PC_CONGESTION_CONTROL_FEEDBACK_INTERPRETER_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>

#include "api/transport/network_types.h"
#include "api/units/data_size.h"
#include "api/units/time_delta.h"
#include "api/units/timestamp.h"
#include "pc/congestion_control_feedback_report.h"
#include "rtc_base/numerics/sequence_number_unwrapper.h"

namespace webrtc {

// Sender side of the congestion control feedback of
// WireProtocol::kDtlsWithFeedback: remembers the packets sent and turns the
// peer's reports on them into TransportPacketsFeedback.
//
// A packet reported as received is forgotten, so later reports on it are
// ignored. One reported as lost is remembered, so that a later report can show
// it recovered.
//
// Receive times follow the peer's report timestamps, anchored to the local
// clock at the first report. They can be compared with each other, but not
// with send times.
class CongestionControlFeedbackInterpreter {
 public:
  // Packets are forgotten once this many sequence numbers back, or this old.
  // Staying within half the sequence number space keeps reports unambiguous.
  static constexpr size_t kMaxHistoryPackets = 16384;
  static constexpr TimeDelta kMaxHistoryAge = TimeDelta::Seconds(60);

  // Packets must be sent in transport sequence number order. `size` includes
  // the overhead up to the IP layer, as SentPacket::size does.
  void OnPacketSent(uint16_t transport_seq, DataSize size, Timestamp send_time);

  // `receive_time` must be on the clock of the send times. Returns the results
  // for the remembered packets that `report` covers, in sequence number order,
  // or nullopt if there are none.
  std::optional<TransportPacketsFeedback> OnFeedbackReceived(
      const CongestionControlFeedbackReport& report,
      Timestamp receive_time);

 private:
  struct SentPacketRecord {
    Timestamp send_time;
    DataSize size;
    bool reported_lost = false;
  };

  void UpdateReportTimeOrigin(uint32_t report_timestamp,
                              Timestamp receive_time);

  SeqNumUnwrapper<uint16_t> unwrapper_;
  // Packets sent and not yet reported as received.
  std::map<int64_t, SentPacketRecord> history_;
  // The highest sequence number that reports covered among the packets sent.
  // Packets up to it are out of flight.
  int64_t last_acked_sequence_number_ = -1;
  DataSize data_in_flight_ = DataSize::Zero();
  // The last report's timestamp on the local clock. Arrival time offsets count
  // back from it.
  Timestamp report_time_origin_ = Timestamp::MinusInfinity();
  std::optional<uint32_t> last_report_timestamp_;
};

}  // namespace webrtc

#endif  // PC_CONGESTION_CONTROL_FEEDBACK_INTERPRETER_H_
