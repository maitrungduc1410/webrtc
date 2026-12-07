/*
 *  Copyright 2017 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "p2p/base/port_interface.h"

#include <cstdint>

#include "api/rtc_error.h"
#include "api/units/time_delta.h"

namespace webrtc {

PortInterface::PortInterface() = default;

PortInterface::~PortInterface() = default;

RTCError PortInterface::SendProbe(TimeDelta /* timeout */,
                                  uint32_t /* probe_id */,
                                  ProbeCallback /* callback */) {
  return RTCError::UnsupportedOperation("Probing is not supported.");
}

}  // namespace webrtc
