/*
 *  Copyright 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef API_SFRAME_SFRAME_MEDIA_ENCRYPTOR_INTERFACE_H_
#define API_SFRAME_SFRAME_MEDIA_ENCRYPTOR_INTERFACE_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "api/ref_count.h"
#include "api/rtc_error.h"

namespace webrtc {

// Encrypts the media of an RTP sender with Sframe. The sender only encrypts;
// keys are managed by whoever created the encryptor. A sender may encrypt on
// several threads at once, e.g. for the encoders of its simulcast layers, so
// implementations must be thread-safe.
class SframeMediaEncryptorInterface : public RefCountInterface {
 public:
  // Writes the Sframe ciphertext of `frame` to `encrypted_frame`, which must
  // hold at least GetMaxCiphertextByteSize() bytes, and returns its size.
  virtual RTCErrorOr<size_t> Encrypt(std::span<const uint8_t> frame,
                                     std::span<const uint8_t> additional_data,
                                     std::span<uint8_t> encrypted_frame) = 0;

  virtual size_t GetMaxCiphertextByteSize(size_t frame_size) const = 0;

 protected:
  ~SframeMediaEncryptorInterface() override = default;
};

}  // namespace webrtc

#endif  // API_SFRAME_SFRAME_MEDIA_ENCRYPTOR_INTERFACE_H_
