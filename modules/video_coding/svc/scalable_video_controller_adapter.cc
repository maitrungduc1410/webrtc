/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "modules/video_coding/svc/scalable_video_controller_adapter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "absl/container/inlined_vector.h"
#include "api/transport/rtp/dependency_descriptor.h"
#include "api/video/video_bitrate_allocation.h"
#include "api/video/video_codec_constants.h"
#include "api/video_codecs/reference_structure_controller.h"
#include "api/video_codecs/scalability_mode.h"
#include "api/video_codecs/video_encoder_factory_interface.h"
#include "api/video_codecs/video_encoder_interface.h"
#include "common_video/generic_frame_descriptor/generic_frame_info.h"
#include "modules/video_coding/svc/create_scalability_structure.h"
#include "modules/video_coding/svc/reference_buffer_manager.h"
#include "modules/video_coding/svc/scalable_video_controller.h"
#include "rtc_base/checks.h"
#include "rtc_base/logging.h"

namespace webrtc {
namespace {

using FrameType = VideoEncoderInterface::FrameType;
using LayerFrameConfig = ScalableVideoController::LayerFrameConfig;

std::optional<int> FindUpdatedLogicalBuffer(const LayerFrameConfig& config) {
  std::optional<int> updated;
  for (const CodecBufferUsage& usage : config.Buffers()) {
    if (usage.updated) {
      RTC_DCHECK(!updated.has_value())
          << "VideoEncoderInterface supports updating at most one buffer.";
      updated = usage.id;
    }
  }
  return updated;
}

bool HasAllPriorTuReferences(
    const LayerFrameConfig& cfg,
    std::span<const std::optional<ReferenceBufferManager::Buffer>>
        logical_to_physical) {
  if (cfg.IsKeyframe()) {
    return true;
  }
  for (const CodecBufferUsage& usage : cfg.Buffers()) {
    if (!usage.referenced) {
      continue;
    }
    RTC_DCHECK_GE(usage.id, 0);
    if (usage.id < 0) {
      return false;
    }
    const size_t id = static_cast<size_t>(usage.id);
    if (id >= logical_to_physical.size() ||
        !logical_to_physical[id].has_value()) {
      return false;
    }
  }
  return true;
}

}  // namespace

std::unique_ptr<ScalableVideoControllerAdapter>
ScalableVideoControllerAdapter::Create(
    ScalabilityMode mode,
    const PredictionConstraints& constraints) {
  return Create(CreateScalabilityStructure(mode), constraints);
}

std::unique_ptr<ScalableVideoControllerAdapter>
ScalableVideoControllerAdapter::Create(
    std::unique_ptr<ScalableVideoController> controller,
    const PredictionConstraints& constraints) {
  if (controller == nullptr) {
    return nullptr;
  }
  const ScalableVideoController::StreamLayersConfig stream_config =
      controller->StreamConfig();
  const int num_spatial_layers = stream_config.num_spatial_layers;
  const int num_temporal_layers = stream_config.num_temporal_layers;
  // Multi-spatial-layer and simulcast modes will be added in a follow-up.
  if (num_spatial_layers != 1 || num_temporal_layers < 1 ||
      num_temporal_layers > static_cast<int>(kMaxTemporalStreams)) {
    return nullptr;
  }
  if (!constraints.supported_frame_types().contains(FrameType::kKeyframe) ||
      !constraints.supported_frame_types().contains(FrameType::kDeltaFrame)) {
    return nullptr;
  }
  if (constraints.max_spatial_layers() < 1 ||
      num_temporal_layers > constraints.max_temporal_layers()) {
    return nullptr;
  }

  const FrameDependencyStructure structure = controller->DependencyStructure();
  int max_template_refs = 0;
  for (const FrameDependencyTemplate& tmpl : structure.templates) {
    max_template_refs =
        std::max(max_template_refs, static_cast<int>(tmpl.frame_diffs.size()));
  }
  if (constraints.max_references() < std::max(1, max_template_refs)) {
    return nullptr;
  }

  const int min_buffers = std::max(1, num_temporal_layers - 1);
  if (constraints.num_buffers() < min_buffers) {
    return nullptr;
  }

  return std::unique_ptr<ScalableVideoControllerAdapter>(
      new ScalableVideoControllerAdapter(std::move(controller), stream_config,
                                         constraints));
}

ScalableVideoControllerAdapter::ScalableVideoControllerAdapter(
    std::unique_ptr<ScalableVideoController> controller,
    const ScalableVideoController::StreamLayersConfig& stream_config,
    const PredictionConstraints& constraints)
    : svc_(std::move(controller)),
      stream_config_(stream_config),
      buffers_(constraints) {
  for (int tid = 0; tid < stream_config_.num_temporal_layers; ++tid) {
    configured_bitrates_.SetBitrate(/*spatial_index=*/0, tid, 1);
  }
}

ScalableVideoControllerAdapter::~ScalableVideoControllerAdapter() = default;

FrameDependencyStructure ScalableVideoControllerAdapter::DependencyStructure()
    const {
  return svc_->DependencyStructure();
}

void ScalableVideoControllerAdapter::OnRatesUpdated(
    const VideoBitrateAllocation& bitrates) {
  configured_bitrates_ = bitrates;
  svc_->OnRatesUpdated(bitrates);
}

std::vector<ReferenceStructureController::LayerFrame>
ScalableVideoControllerAdapter::NextTemporalUnit(
    const VideoEncoderInterface::TemporalUnitSettings& tu_settings,
    TemporalUnitType type) {
  RTC_DCHECK(!pending_frame_.has_value())
      << "Previous temporal unit has not completed.";
  if (!IsBaseLayerActive()) {
    restart_needed_ = true;
    ReleaseAllBuffers();
    return {};
  }

  const bool restart = type == TemporalUnitType::kKeyframe || restart_needed_;
  std::vector<LayerFrameConfig> configs = svc_->NextFrameConfig(restart);
  if (configs.empty()) {
    restart_needed_ = true;
    return {};
  }
  if (restart) {
    // `svc_->NextFrameConfig(true)` already persisted the restart state even if
    // this temporal unit fails to encode.
    restart_needed_ = false;
  }

  RTC_DCHECK_EQ(configs.size(), 1u);
  LayerFrameConfig cfg = std::move(configs[0]);

  // Verify every required prior-TU reference still has a populated physical
  // buffer; otherwise fall back to a clean keyframe restart.
  if (!HasAllPriorTuReferences(cfg, logical_to_physical_)) {
    configs = svc_->NextFrameConfig(/*restart=*/true);
    if (configs.empty()) {
      restart_needed_ = true;
      return {};
    }
    RTC_DCHECK_EQ(configs.size(), 1u);
    cfg = std::move(configs[0]);
  }

  const FrameType frame_type =
      cfg.IsKeyframe() ? FrameType::kKeyframe : FrameType::kDeltaFrame;
  if (cfg.IsKeyframe()) {
    ReleaseAllBuffers();
  }

  std::vector<ReferenceBuffer> prior_tu_refs;
  if (!cfg.IsKeyframe()) {
    for (const CodecBufferUsage& usage : cfg.Buffers()) {
      if (!usage.referenced) {
        continue;
      }
      std::optional<ReferenceBuffer> prior = GetLogicalMapping(usage.id);
      RTC_DCHECK(prior.has_value());
      if (prior.has_value()) {
        prior_tu_refs.push_back(*prior);
      }
    }
  }
  prior_tu_refs = buffers_.SortByRecency(prior_tu_refs);
  std::vector<int> reference_ids;
  reference_ids.reserve(prior_tu_refs.size());
  for (const ReferenceBuffer& ref : prior_tu_refs) {
    reference_ids.push_back(ref.id);
  }

  PendingFrame pending{.config = cfg,
                       .type = frame_type,
                       .timestamp = tu_settings.presentation_timestamp()};
  pending.update_logical_id = FindUpdatedLogicalBuffer(cfg);
  if (pending.update_logical_id.has_value()) {
    const std::optional<ReferenceBuffer> existing =
        GetLogicalMapping(*pending.update_logical_id);
    if (!existing.has_value()) {
      pending.update_buffer = buffers_.ReserveBuffer(/*spatial_id=*/0);
    } else if (buffers_.NumFreeBuffers(/*spatial_id=*/0) == 0) {
      // No spare buffer: update in place. Clear the logical mapping immediately
      // because `ReReserveInPlace()` releases the prior frame, preserving the
      // invariant that `logical_to_physical_` only points to populated,
      // non-reserved buffers.
      SetLogicalMapping(*pending.update_logical_id, std::nullopt);
      pending.update_buffer = ReReserveInPlace(*existing);
      pending.in_place = true;
    } else {
      // Reserve a spare buffer so the previous frame stays intact on failure or
      // rollback.
      pending.superseded_buffer = *existing;
      pending.update_buffer = buffers_.ReserveBuffer(/*spatial_id=*/0);
    }
    RTC_DCHECK(pending.update_buffer.has_value());
    if (!pending.update_buffer.has_value()) {
      restart_needed_ = true;
      return {};
    }
  }

  LayerFrame frame;
  frame.rollback_allowed = !pending.in_place;
  frame.settings.set_frame_type(pending.type);
  frame.settings.set_spatial_id(cfg.SpatialId());
  frame.settings.set_temporal_id(cfg.TemporalId());
  frame.settings.set_reference_buffers(reference_ids);
  if (pending.update_buffer.has_value()) {
    frame.settings.set_update_buffer(pending.update_buffer->id);
  }

  pending_frame_ = std::move(pending);
  std::vector<LayerFrame> frames;
  frames.push_back(std::move(frame));
  return frames;
}

std::optional<ReferenceStructureController::FrameDescriptor>
ScalableVideoControllerAdapter::OnEncodeDone(
    int spatial_id,
    const VideoEncoderInterface::EncodeResult& result) {
  RTC_DCHECK(pending_frame_.has_value());
  RTC_DCHECK_EQ(pending_frame_->config.SpatialId(), spatial_id);
  if (!pending_frame_.has_value() ||
      pending_frame_->config.SpatialId() != spatial_id) {
    return std::nullopt;
  }
  PendingFrame frame = std::move(*pending_frame_);
  pending_frame_.reset();

  const auto* data = std::get_if<VideoEncoderInterface::EncodedData>(&result);
  if (data == nullptr) {
    if (frame.update_buffer.has_value()) {
      buffers_.ReleaseBuffer(*frame.update_buffer);
    }
    if (frame.in_place) {
      restart_needed_ = true;
    }
    return std::nullopt;
  }

  const int tid = frame.config.TemporalId();

  if (data->frame_type != frame.type) {
    if (data->frame_type != FrameType::kKeyframe) {
      // Contract violation: encoder failed to honor a requested frame type
      // (e.g. returned kDeltaFrame when kKeyframe was requested). Reject this
      // frame and force a clean restart on the next TU.
      RTC_LOG(LS_ERROR) << "Unexpected frame type "
                        << static_cast<int>(data->frame_type) << " (requested "
                        << static_cast<int>(frame.type)
                        << ") violates VideoEncoderInterface contract.";
      if (frame.update_buffer.has_value()) {
        buffers_.ReleaseBuffer(*frame.update_buffer);
      }
      restart_needed_ = true;
      return std::nullopt;
    }

    // Unsolicited keyframe: reconcile by resetting `svc_` to a keyframe so
    // DTIs, chains, temporal id (0), and buffer tracking stay consistent.
    std::vector<LayerFrameConfig> key_configs =
        svc_->NextFrameConfig(/*restart=*/true);
    if (key_configs.empty()) {
      if (frame.update_buffer.has_value()) {
        buffers_.ReleaseBuffer(*frame.update_buffer);
      }
      ReleaseAllBuffers();
      restart_needed_ = true;
      return std::nullopt;
    }
    RTC_DCHECK_EQ(key_configs.size(), 1u);
    const LayerFrameConfig& key_config = key_configs[0];
    if (frame.update_buffer.has_value()) {
      buffers_.SetBufferMetadata(*frame.update_buffer,
                                 {.type = FrameType::kKeyframe,
                                  .spatial_id = 0,
                                  .temporal_id = 0,
                                  .timestamp = frame.timestamp});
      if (frame.superseded_buffer.has_value()) {
        buffers_.ReleaseBuffer(*frame.superseded_buffer);
      }
      PruneReleasedMappings();
      std::optional<int> key_logical_id = FindUpdatedLogicalBuffer(key_config);
      if (key_logical_id.has_value() && *key_logical_id >= 0) {
        SetLogicalMapping(*key_logical_id, *frame.update_buffer);
      } else {
        buffers_.ReleaseBuffer(*frame.update_buffer);
        restart_needed_ = true;
      }
      return BuildFrameDescriptor(svc_->OnEncodeDone(key_config),
                                  /*resets_chains=*/true);
    }

    // No `update_buffer` was specified (e.g. a discardable T1/T2 slot), so
    // prior references are invalidated and the next TU must plan a keyframe
    // with an explicit `update_buffer`.
    ReleaseAllBuffers();
    restart_needed_ = true;
    GenericFrameInfo info = svc_->OnEncodeDone(key_config);
    for (CodecBufferUsage& usage : info.encoder_buffers) {
      usage.referenced = false;
      usage.updated = false;
    }
    return BuildFrameDescriptor(info, /*resets_chains=*/true);
  }

  if (frame.update_buffer.has_value()) {
    buffers_.SetBufferMetadata(*frame.update_buffer,
                               {.type = frame.type,
                                .spatial_id = 0,
                                .temporal_id = tid,
                                .timestamp = frame.timestamp});
    SetLogicalMapping(*frame.update_logical_id, *frame.update_buffer);
    if (frame.superseded_buffer.has_value()) {
      buffers_.ReleaseBuffer(*frame.superseded_buffer);
    }
  }
  if (tid == 0) {
    // Frames after a T0 frame must not reference higher temporal layers
    // preceding it.
    buffers_.ReleaseAllHigherTemporalLayers(/*spatial_id=*/0,
                                            /*temporal_id=*/0);
  }
  if (stream_config_.num_temporal_layers > 1) {
    buffers_.ReleaseAllHigherTemporalLayers(
        /*spatial_id=*/0, stream_config_.num_temporal_layers - 2);
  }
  PruneReleasedMappings();

  return BuildFrameDescriptor(
      svc_->OnEncodeDone(frame.config),
      /*resets_chains=*/frame.type != FrameType::kDeltaFrame);
}

ReferenceStructureController::FrameDescriptor
ScalableVideoControllerAdapter::BuildFrameDescriptor(
    const GenericFrameInfo& info,
    bool resets_chains) {
  const int64_t frame_id = ++next_frame_id_;
  if (resets_chains) {
    chain_diff_calculator_.Reset(info.part_of_chain);
  }
  FrameDescriptor descriptor;
  FrameDependencyTemplate& deps = descriptor.frame_dependencies;
  deps.spatial_id = info.spatial_id;
  deps.temporal_id = info.temporal_id;
  deps.decode_target_indications = info.decode_target_indications;
  if (!info.encoder_buffers.empty()) {
    for (int64_t base : frame_deps_calculator_.FromBuffersUsage(
             frame_id, info.encoder_buffers)) {
      deps.frame_diffs.push_back(static_cast<int>(frame_id - base));
    }
  }
  for (int diff : chain_diff_calculator_.From(frame_id, info.part_of_chain)) {
    deps.chain_diffs.push_back(diff);
  }
  const size_t num_decode_targets = info.decode_target_indications.size();
  const uint32_t mask =
      num_decode_targets >= 32
          ? ~uint32_t{0}
          : (num_decode_targets == 0
                 ? uint32_t{0}
                 : (~uint32_t{0}) >> (32 - num_decode_targets));
  descriptor.active_decode_targets_bitmask =
      static_cast<uint32_t>(info.active_decode_targets.to_ulong()) & mask;
  return descriptor;
}

bool ScalableVideoControllerAdapter::IsBaseLayerActive() const {
  return configured_bitrates_.GetBitrate(/*spatial_index=*/0,
                                         /*temporal_index=*/0) > 0;
}

std::optional<ScalableVideoControllerAdapter::ReferenceBuffer>
ScalableVideoControllerAdapter::GetLogicalMapping(int logical_id) const {
  if (logical_id < 0 ||
      static_cast<size_t>(logical_id) >= logical_to_physical_.size()) {
    return std::nullopt;
  }
  return logical_to_physical_[logical_id];
}

void ScalableVideoControllerAdapter::SetLogicalMapping(
    int logical_id,
    std::optional<ReferenceBuffer> buffer) {
  RTC_DCHECK_GE(logical_id, 0);
  if (logical_id < 0) {
    return;
  }
  if (static_cast<size_t>(logical_id) >= logical_to_physical_.size()) {
    if (!buffer.has_value()) {
      return;
    }
    logical_to_physical_.resize(logical_id + 1);
  }
  logical_to_physical_[logical_id] = buffer;
}

void ScalableVideoControllerAdapter::ReleaseAllBuffers() {
  buffers_.ReleaseAllBuffers(/*spatial_id=*/0);
  logical_to_physical_.clear();
}

void ScalableVideoControllerAdapter::PruneReleasedMappings() {
  for (std::optional<ReferenceBuffer>& mapped : logical_to_physical_) {
    if (mapped.has_value() && !buffers_.GetMetadata(*mapped).has_value()) {
      mapped.reset();
    }
  }
}

std::optional<ScalableVideoControllerAdapter::ReferenceBuffer>
ScalableVideoControllerAdapter::ReReserveInPlace(ReferenceBuffer buffer) {
  buffers_.ReleaseBuffer(buffer);
  std::vector<ReferenceBuffer> skipped;
  while (std::optional<ReferenceBuffer> candidate =
             buffers_.ReserveBuffer(/*spatial_id=*/0)) {
    if (candidate->id == buffer.id) {
      for (const ReferenceBuffer& other : skipped) {
        buffers_.ReleaseBuffer(other);
      }
      return *candidate;
    }
    skipped.push_back(*candidate);
  }
  for (const ReferenceBuffer& other : skipped) {
    buffers_.ReleaseBuffer(other);
  }
  return buffers_.ReserveBuffer(/*spatial_id=*/0);
}

}  // namespace webrtc
