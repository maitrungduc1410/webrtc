/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef MODULES_VIDEO_CODING_SVC_SCALABLE_VIDEO_CONTROLLER_ADAPTER_H_
#define MODULES_VIDEO_CODING_SVC_SCALABLE_VIDEO_CONTROLLER_ADAPTER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "absl/container/inlined_vector.h"
#include "api/transport/rtp/dependency_descriptor.h"
#include "api/units/timestamp.h"
#include "api/video/video_bitrate_allocation.h"
#include "api/video/video_codec_constants.h"
#include "api/video_codecs/reference_structure_controller.h"
#include "api/video_codecs/scalability_mode.h"
#include "api/video_codecs/video_encoder_interface.h"
#include "modules/video_coding/chain_diff_calculator.h"
#include "modules/video_coding/frame_dependencies_calculator.h"
#include "modules/video_coding/svc/reference_buffer_manager.h"
#include "modules/video_coding/svc/scalable_video_controller.h"

namespace webrtc {

struct GenericFrameInfo;

// Adapts a `ScalableVideoController` (such as the W3C scalability structures
// returned by `CreateScalabilityStructure()`) to `ReferenceStructureController`
// by mapping its logical reference slots onto physical encoder buffers managed
// by `ReferenceBufferManager`.
//
// Currently supports single-spatial-layer (temporal scalability) modes only;
// multi-spatial-layer and simulcast support will be added in a follow-up.
class ScalableVideoControllerAdapter final
    : public ReferenceStructureController {
 public:
  using PredictionConstraints = ReferenceBufferManager::PredictionConstraints;

  // Returns nullptr if `mode` is unsupported by `CreateScalabilityStructure()`
  // or incompatible with `constraints`.
  static std::unique_ptr<ScalableVideoControllerAdapter> Create(
      ScalabilityMode mode,
      const PredictionConstraints& constraints);

  // Returns nullptr if `controller` is null or incompatible with `constraints`.
  //
  // Assumptions on custom `ScalableVideoController` implementations (satisfied
  // by all built-in single-spatial-layer W3C scalability structures):
  // - `num_spatial_layers == 1` and
  //   `1 <= num_temporal_layers <= kMaxTemporalStreams`.
  // - Logical buffer ids are non-negative, and each `LayerFrameConfig` updates
  //   at most one buffer.
  // - Keeps at most `max(1, num_temporal_layers - 1)` cross-temporal-unit
  //   buffers.
  static std::unique_ptr<ScalableVideoControllerAdapter> Create(
      std::unique_ptr<ScalableVideoController> controller,
      const PredictionConstraints& constraints);

  ~ScalableVideoControllerAdapter() override;

  int num_spatial_layers() const override {
    return stream_config_.num_spatial_layers;
  }

  FrameDependencyStructure DependencyStructure() const override;

  void OnRatesUpdated(const VideoBitrateAllocation& bitrates) override;

  std::vector<LayerFrame> NextTemporalUnit(
      const VideoEncoderInterface::TemporalUnitSettings& tu_settings,
      TemporalUnitType type) override;

  std::optional<FrameDescriptor> OnEncodeDone(
      int spatial_id,
      const VideoEncoderInterface::EncodeResult& result) override;

 private:
  using ReferenceBuffer = ReferenceBufferManager::Buffer;

  struct PendingFrame {
    ScalableVideoController::LayerFrameConfig config;
    VideoEncoderInterface::FrameType type =
        VideoEncoderInterface::FrameType::kDeltaFrame;
    Timestamp timestamp = Timestamp::Zero();
    std::optional<int> update_logical_id;
    std::optional<ReferenceBuffer> update_buffer;
    // Physical buffer holding the previous frame of `update_logical_id`,
    // released once `update_buffer` is populated on encode success.
    std::optional<ReferenceBuffer> superseded_buffer;
    // `update_buffer` replaces the previous frame in place.
    bool in_place = false;
  };

  ScalableVideoControllerAdapter(
      std::unique_ptr<ScalableVideoController> controller,
      const ScalableVideoController::StreamLayersConfig& stream_config,
      const PredictionConstraints& constraints);

  FrameDescriptor BuildFrameDescriptor(const GenericFrameInfo& info,
                                       bool resets_chains);
  bool IsBaseLayerActive() const;
  std::optional<ReferenceBuffer> GetLogicalMapping(int logical_id) const;
  void SetLogicalMapping(int logical_id, std::optional<ReferenceBuffer> buffer);
  void ReleaseAllBuffers();
  void PruneReleasedMappings();
  std::optional<ReferenceBuffer> ReReserveInPlace(ReferenceBuffer buffer);

  const std::unique_ptr<ScalableVideoController> svc_;
  const ScalableVideoController::StreamLayersConfig stream_config_;
  ReferenceBufferManager buffers_;
  VideoBitrateAllocation configured_bitrates_;
  // Maps a logical buffer id from `ScalableVideoController::LayerFrameConfig`
  // to the physical `ReferenceBufferManager::Buffer` currently holding it.
  absl::InlinedVector<std::optional<ReferenceBuffer>, kMaxEncoderBuffers>
      logical_to_physical_;
  bool restart_needed_ = false;
  std::optional<PendingFrame> pending_frame_;
  int64_t next_frame_id_ = 0;
  FrameDependenciesCalculator frame_deps_calculator_;
  ChainDiffCalculator chain_diff_calculator_;
};

}  // namespace webrtc

#endif  // MODULES_VIDEO_CODING_SVC_SCALABLE_VIDEO_CONTROLLER_ADAPTER_H_
