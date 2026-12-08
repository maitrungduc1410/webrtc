/*
 *  Copyright 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef MODULES_SFRAME_SFRAME_MEDIA_ENCRYPTOR_INTERNAL_H_
#define MODULES_SFRAME_SFRAME_MEDIA_ENCRYPTOR_INTERNAL_H_

#include <cstdint>
#include <span>

#include "api/rtc_error.h"
#include "api/sframe/sframe_media_encryptor_interface.h"

namespace webrtc {

// A media encryptor whose key is set synchronously.
class SframeMediaEncryptorInternal : public SframeMediaEncryptorInterface {
 public:
  virtual RTCError SetEncryptionKey(uint64_t key_id,
                                    std::span<const uint8_t> key_material) = 0;

 protected:
  ~SframeMediaEncryptorInternal() override = default;
};

}  // namespace webrtc

#endif  // MODULES_SFRAME_SFRAME_MEDIA_ENCRYPTOR_INTERNAL_H_
