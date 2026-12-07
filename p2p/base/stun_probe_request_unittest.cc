/*
 *  Copyright 2026 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "p2p/base/stun_probe_request.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "api/environment/environment.h"
#include "api/transport/stun.h"
#include "api/units/time_delta.h"
#include "api/units/timestamp.h"
#include "p2p/base/port_interface.h"
#include "p2p/base/stun_request.h"
#include "rtc_base/socket_address.h"
#include "test/create_test_environment.h"
#include "test/gtest.h"
#include "test/time_controller/simulated_time_controller.h"

namespace webrtc {
namespace {

constexpr TimeDelta kTimeout = TimeDelta::Millis(500);
constexpr uint32_t kProbeId = 17;
const SocketAddress kServerAddr("11.11.11.11", 3478);

class StunProbeRequestTest : public ::testing::Test {
 public:
  StunProbeRequestTest()
      : time_controller_(Timestamp::Seconds(12345)),
        env_(CreateTestEnvironment({.time = &time_controller_})),
        manager_(
            time_controller_.GetMainThread(),
            [this](std::span<const uint8_t> /* data */, StunRequest* request) {
              ++packets_sent_;
              if (fail_send_) {
                static_cast<StunProbeRequest*>(request)->OnSendFailed();
              }
            }) {}

  // Sends a probe and returns a pointer to it, valid until it completes.
  StunProbeRequest* SendProbe() {
    auto request = std::make_unique<StunProbeRequest>(
        env_, manager_, kServerAddr, kTimeout, kProbeId,
        [this](const ProbeResult& r) {
          ++results_received_;
          result_ = r;
        });
    StunProbeRequest* raw = request.get();
    manager_.Send(std::move(request));
    return raw;
  }

  bool Respond(const StunProbeRequest* request, StunMessageType type) {
    StunMessage response(type, request->msg()->transaction_id());
    return manager_.CheckResponse(&response);
  }

 protected:
  GlobalSimulatedTimeController time_controller_;
  const Environment env_;
  int packets_sent_ = 0;
  bool fail_send_ = false;
  int results_received_ = 0;
  std::optional<ProbeResult> result_;
  // Declared last so pending probe callbacks run before the fields above are
  // destroyed.
  StunRequestManager manager_;
};

TEST_F(StunProbeRequestTest, SendsUnauthenticatedBindingRequest) {
  StunProbeRequest* request = SendProbe();
  EXPECT_EQ(packets_sent_, 1);
  EXPECT_EQ(request->msg()->type(), STUN_BINDING_REQUEST);
  EXPECT_FALSE(request->AuthenticationRequired());
  EXPECT_EQ(request->server_addr(), kServerAddr);
}

TEST_F(StunProbeRequestTest, SuccessResponseReportsRttAndProbeId) {
  StunProbeRequest* request = SendProbe();
  time_controller_.AdvanceTime(TimeDelta::Millis(30));
  EXPECT_FALSE(result_.has_value());

  ASSERT_TRUE(Respond(request, STUN_BINDING_RESPONSE));
  ASSERT_TRUE(result_.has_value());
  EXPECT_EQ(result_->probe_id, kProbeId);
  EXPECT_EQ(result_->status, SendProbeStatus::kSuccess);
  EXPECT_EQ(result_->rtt, TimeDelta::Millis(30));
  EXPECT_TRUE(manager_.empty());
}

TEST_F(StunProbeRequestTest, ErrorResponseCountsAsAnswer) {
  StunProbeRequest* request = SendProbe();
  time_controller_.AdvanceTime(TimeDelta::Millis(20));

  ASSERT_TRUE(Respond(request, STUN_BINDING_ERROR_RESPONSE));
  ASSERT_TRUE(result_.has_value());
  EXPECT_EQ(result_->status, SendProbeStatus::kSuccess);
  EXPECT_EQ(result_->rtt, TimeDelta::Millis(20));
}

TEST_F(StunProbeRequestTest, TimesOutWithoutRetransmission) {
  SendProbe();
  time_controller_.AdvanceTime(kTimeout - TimeDelta::Millis(1));
  EXPECT_FALSE(result_.has_value());

  time_controller_.AdvanceTime(TimeDelta::Millis(1));
  ASSERT_TRUE(result_.has_value());
  EXPECT_EQ(result_->probe_id, kProbeId);
  EXPECT_EQ(result_->status, SendProbeStatus::kTimeout);
  EXPECT_FALSE(result_->rtt.has_value());
  EXPECT_TRUE(manager_.empty());

  // A regular STUN request would have been retransmitted several times.
  time_controller_.AdvanceTime(TimeDelta::Seconds(10));
  EXPECT_EQ(packets_sent_, 1);
  EXPECT_EQ(results_received_, 1);
}

TEST_F(StunProbeRequestTest, LateResponseAfterTimeoutIsIgnored) {
  StunProbeRequest* request = SendProbe();
  const std::string transaction_id = request->msg()->transaction_id();
  time_controller_.AdvanceTime(kTimeout);
  ASSERT_TRUE(result_.has_value());
  EXPECT_EQ(result_->status, SendProbeStatus::kTimeout);

  StunMessage response(STUN_BINDING_RESPONSE, transaction_id);
  EXPECT_FALSE(manager_.CheckResponse(&response));
  EXPECT_EQ(results_received_, 1);
}

TEST_F(StunProbeRequestTest, SendFailureReportsFailedWithoutWaitingForTimeout) {
  fail_send_ = true;
  SendProbe();
  EXPECT_FALSE(result_.has_value());

  time_controller_.AdvanceTime(TimeDelta::Zero());
  ASSERT_TRUE(result_.has_value());
  EXPECT_EQ(result_->probe_id, kProbeId);
  EXPECT_EQ(result_->status, SendProbeStatus::kFailed);
  EXPECT_FALSE(result_->rtt.has_value());
  EXPECT_EQ(packets_sent_, 1);
}

TEST_F(StunProbeRequestTest, ClearingManagerReportsCancelled) {
  SendProbe();
  manager_.Clear();
  ASSERT_TRUE(result_.has_value());
  EXPECT_EQ(result_->probe_id, kProbeId);
  EXPECT_EQ(result_->status, SendProbeStatus::kCancelled);

  // No further callbacks once cancelled.
  time_controller_.AdvanceTime(TimeDelta::Seconds(10));
  EXPECT_EQ(results_received_, 1);
}

}  // namespace
}  // namespace webrtc
