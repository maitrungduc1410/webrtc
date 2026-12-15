/*
 *  Copyright 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef MODULES_SFRAME_SFRAME_MEDIA_DECRYPTOR_INTERNAL_H_
#define MODULES_SFRAME_SFRAME_MEDIA_DECRYPTOR_INTERNAL_H_

#include <cstdint>
#include <span>

#include "api/rtc_error.h"
#include "api/sframe/sframe_media_decryptor_interface.h"

namespace webrtc {

// A media decryptor whose keys are added and removed synchronously.
class SframeMediaDecryptorInternal : public SframeMediaDecryptorInterface {
 public:
  virtual RTCError AddDecryptionKey(uint64_t key_id,
                                    std::span<const uint8_t> key_material) = 0;

  virtual RTCError RemoveDecryptionKey(uint64_t key_id) = 0;

 protected:
  ~SframeMediaDecryptorInternal() override = default;
};

}  // namespace webrtc

#endif  // MODULES_SFRAME_SFRAME_MEDIA_DECRYPTOR_INTERNAL_H_
