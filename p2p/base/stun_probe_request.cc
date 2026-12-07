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
#include <utility>

#include "api/environment/environment.h"
#include "api/transport/stun.h"
#include "api/units/time_delta.h"
#include "p2p/base/port_interface.h"
#include "p2p/base/stun_request.h"
#include "rtc_base/checks.h"
#include "rtc_base/socket_address.h"

namespace webrtc {

StunProbeRequest::StunProbeRequest(const Environment& env,
                                   StunRequestManager& manager,
                                   const SocketAddress& server_addr,
                                   TimeDelta timeout,
                                   uint32_t probe_id,
                                   ProbeCallback callback)
    : StunRequest(env,
                  manager,
                  std::make_unique<StunMessage>(STUN_BINDING_REQUEST)),
      server_addr_(server_addr),
      timeout_(timeout),
      probe_id_(probe_id),
      callback_(std::move(callback)) {
  RTC_DCHECK(callback_);
  RTC_DCHECK(timeout_.IsFinite());
  RTC_DCHECK_GT(timeout_, TimeDelta::Zero());
  // Binding requests towards STUN/TURN servers are not authenticated.
  SetAuthenticationRequired(false);
}

StunProbeRequest::~StunProbeRequest() {
  // Guarantees that the callback is invoked exactly once, also when the
  // request is dropped by its StunRequestManager without completing.
  Complete({.status = SendProbeStatus::kCancelled});
}

void StunProbeRequest::OnResponse(StunMessage* /* response */) {
  Complete({.status = SendProbeStatus::kSuccess, .rtt = Elapsed()});
}

void StunProbeRequest::OnErrorResponse(StunMessage* /* response */) {
  // An error response still proves that the path to the server works.
  Complete({.status = SendProbeStatus::kSuccess, .rtt = Elapsed()});
}

void StunProbeRequest::OnTimeout() {
  Complete({.status = send_failed_ ? SendProbeStatus::kFailed
                                   : SendProbeStatus::kTimeout});
}

void StunProbeRequest::OnSent() {
  StunRequest::OnSent();
  // Never retransmit; the next scheduled "send" reports the timeout instead.
  set_timed_out();
}

int StunProbeRequest::resend_delay() {
  // If sending failed, report it as soon as possible.
  return send_failed_ ? 0 : timeout_.ms<int>();
}

void StunProbeRequest::Complete(const ProbeResult& result) {
  if (!callback_) {
    return;
  }
  ProbeCallback callback = std::move(callback_);
  callback_ = nullptr;
  ProbeResult with_id = result;
  with_id.probe_id = probe_id_;
  std::move(callback)(with_id);
}

}  // namespace webrtc
