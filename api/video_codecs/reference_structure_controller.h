/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef API_VIDEO_CODECS_REFERENCE_STRUCTURE_CONTROLLER_H_
#define API_VIDEO_CODECS_REFERENCE_STRUCTURE_CONTROLLER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "api/transport/rtp/dependency_descriptor.h"
#include "api/video/video_bitrate_allocation.h"
#include "api/video_codecs/video_encoder_factory_interface.h"
#include "api/video_codecs/video_encoder_interface.h"

namespace webrtc {

// NOTE: This interface is for prototyping purposes only and may change without
// prior notice.
//
// Plans the reference structure (frame types, layer ids, and encoder
// reference/update buffer assignments) for temporal units encoded with
// `VideoEncoderInterface`, and produces dependency descriptor metadata for RTP
// packetization.
//
// Layer resolutions are intentionally owned by the caller (e.g. to support
// same-resolution quality layers or custom per-layer scaling).
//
// Usage per temporal unit: call `NextTemporalUnit()`, complete the returned
// settings (resolutions, rate options, effort level, frame output) and encode,
// then report the outcome of each returned layer frame via `OnEncodeDone()`, in
// spatial layer order, before the next call to `NextTemporalUnit()`.
class ReferenceStructureController {
 public:
  enum class TemporalUnitType {
    // Normal progression through the reference structure.
    kRegular,
    // Forces a keyframe temporal unit restarting all spatial layers.
    kKeyframe,
  };

  struct LayerFrame {
    VideoEncoderInterface::FrameEncodeSettings settings;
    // The frame does not overwrite a buffer holding a frame that is still
    // needed, so it can be re-encoded with the same settings (updated QP) or
    // rolled back by reporting an error to `OnEncodeDone()` without breaking
    // existing tracked reference state.
    bool rollback_allowed = true;
  };

  // Per-frame metadata for the RTP dependency descriptor.
  // `frame_dependencies.frame_diffs` and `frame_dependencies.chain_diffs`
  // assume each committed frame returned by `OnEncodeDone()` increments the
  // frame id by one.
  struct FrameDescriptor {
    FrameDependencyTemplate frame_dependencies;
    // Bit `i` indicates whether decode target `i` is active.
    uint32_t active_decode_targets_bitmask = ~uint32_t{0};
  };

  virtual ~ReferenceStructureController() = default;

  virtual int num_spatial_layers() const = 0;

  // Returns the dependency descriptor template structure for the stream.
  // `resolutions` is left empty for the caller to populate.
  virtual FrameDependencyStructure DependencyStructure() const = 0;

  // Layers with zero bitrate are disabled.
  virtual void OnRatesUpdated(const VideoBitrateAllocation& bitrates) = 0;

  // Returns at most one frame per spatial layer, in increasing spatial id
  // order, or an empty vector if all layers are disabled.
  virtual std::vector<LayerFrame> NextTemporalUnit(
      const VideoEncoderInterface::TemporalUnitSettings& tu_settings,
      TemporalUnitType type) = 0;

  // Reports the outcome of encoding the frame of `spatial_id`. Returns
  // `FrameDescriptor` describing the committed frame on success, or
  // `std::nullopt` if the encode failed or was discarded.
  //
  // Unsolicited keyframes (`EncodedData::frame_type == kKeyframe` when another
  // frame type was requested):
  // - For single-spatial-layer streams (`num_spatial_layers() == 1`),
  //   unsolicited keyframes are supported (e.g. encoders with a fixed keyframe
  //   interval): the controller resets its reference state and returns a
  //   keyframe `FrameDescriptor`.
  virtual std::optional<FrameDescriptor> OnEncodeDone(
      int spatial_id,
      const VideoEncoderInterface::EncodeResult& result) = 0;
};

class ReferenceStructureControllerFactory {
 public:
  using PredictionConstraints =
      VideoEncoderFactoryInterface::Capabilities::PredictionConstraints;

  virtual ~ReferenceStructureControllerFactory() = default;

  // Returns nullptr if the encoder's `constraints` cannot support the reference
  // structure.
  [[nodiscard]] virtual std::unique_ptr<ReferenceStructureController> Create(
      const PredictionConstraints& constraints) const = 0;
};

}  // namespace webrtc

#endif  // API_VIDEO_CODECS_REFERENCE_STRUCTURE_CONTROLLER_H_
