/*
 *  Copyright 2026 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef P2P_BASE_STUN_PROBE_REQUEST_H_
#define P2P_BASE_STUN_PROBE_REQUEST_H_

#include <cstdint>

#include "api/environment/environment.h"
#include "api/transport/stun.h"
#include "api/units/time_delta.h"
#include "p2p/base/port_interface.h"
#include "p2p/base/stun_request.h"
#include "rtc_base/socket_address.h"

namespace webrtc {

// A STUN Binding request used to implement PortInterface::SendProbe(). It is
// sent exactly once (never retransmitted) and reports its outcome via a
// ProbeCallback. Any response, success or error, counts as an answer. If the
// request is destroyed before it completes (e.g. because its
// StunRequestManager was cleared or destroyed), the callback is invoked with
// SendProbeStatus::kCancelled.
class StunProbeRequest : public StunRequest {
 public:
  StunProbeRequest(const Environment& env,
                   StunRequestManager& manager,
                   const SocketAddress& server_addr,
                   TimeDelta timeout,
                   uint32_t probe_id,
                   ProbeCallback callback);
  ~StunProbeRequest() override;

  const SocketAddress& server_addr() const { return server_addr_; }

  // To be called by the owning port if sending the request failed. The probe
  // then completes with SendProbeStatus::kFailed without waiting for the
  // timeout.
  void OnSendFailed() { send_failed_ = true; }

 protected:
  void OnResponse(StunMessage* response) override;
  void OnErrorResponse(StunMessage* response) override;
  void OnTimeout() override;
  void OnSent() override;
  int resend_delay() override;

 private:
  void Complete(const ProbeResult& result);

  const SocketAddress server_addr_;
  const TimeDelta timeout_;
  const uint32_t probe_id_;
  ProbeCallback callback_;
  bool send_failed_ = false;
};

}  // namespace webrtc

#endif  // P2P_BASE_STUN_PROBE_REQUEST_H_
