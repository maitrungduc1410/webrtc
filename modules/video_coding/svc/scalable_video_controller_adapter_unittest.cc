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

#include <bitset>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/string_view.h"
#include "api/transport/rtp/dependency_descriptor.h"
#include "api/units/time_delta.h"
#include "api/units/timestamp.h"
#include "api/video/video_bitrate_allocation.h"
#include "api/video/video_codec_constants.h"
#include "api/video_codecs/reference_structure_controller.h"
#include "api/video_codecs/scalability_mode.h"
#include "api/video_codecs/scalability_mode_reference_structure_controller_factory.h"
#include "api/video_codecs/video_encoder_interface.h"
#include "common_video/generic_frame_descriptor/generic_frame_info.h"
#include "modules/video_coding/chain_diff_calculator.h"
#include "modules/video_coding/frame_dependencies_calculator.h"
#include "modules/video_coding/svc/create_scalability_structure.h"
#include "modules/video_coding/svc/scalability_mode_util.h"
#include "modules/video_coding/svc/scalability_structure_test_helpers.h"
#include "modules/video_coding/svc/scalable_video_controller.h"
#include "test/gmock.h"
#include "test/gtest.h"

namespace webrtc {
namespace {

using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Ge;
using ::testing::IsEmpty;
using ::testing::IsNull;
using ::testing::NotNull;
using ::testing::SizeIs;
using ::testing::TestWithParam;
using ::testing::UnorderedElementsAreArray;
using ::testing::Values;
using ::testing::ValuesIn;

using PredictionConstraints =
    ScalableVideoControllerAdapter::PredictionConstraints;
using FrameDescriptor = ReferenceStructureController::FrameDescriptor;
using FrameType = VideoEncoderInterface::FrameType;
using LayerFrame = ReferenceStructureController::LayerFrame;
using TemporalUnitSettings = VideoEncoderInterface::TemporalUnitSettings;
using TemporalUnitType = ReferenceStructureController::TemporalUnitType;

PredictionConstraints Constraints(int num_buffers) {
  PredictionConstraints constraints;
  constraints.set_num_buffers(num_buffers);
  constraints.set_max_references(2);
  constraints.set_max_temporal_layers(3);
  constraints.set_max_spatial_layers(1);
  constraints.set_supported_frame_types(
      {FrameType::kKeyframe, FrameType::kDeltaFrame});
  return constraints;
}

VideoEncoderInterface::EncodeResult Success(FrameType type) {
  return VideoEncoderInterface::EncodedData{.frame_type = type,
                                            .encoded_qp = 30};
}

// The properties of a frame that are signaled in the dependency descriptor.
struct FrameSummary {
  int spatial_id = 0;
  int temporal_id = 0;
  bool keyframe = false;
  std::vector<DecodeTargetIndication> dtis;
  std::vector<int> frame_diffs;
  std::vector<int> chain_diffs;
  std::string active_decode_targets;

  bool operator==(const FrameSummary&) const = default;
};

void PrintTo(const FrameSummary& f, std::ostream* os) {
  *os << "{S" << f.spatial_id << "T" << f.temporal_id
      << (f.keyframe ? " key" : "") << " dtis=";
  for (DecodeTargetIndication dti : f.dtis) {
    *os << absl::string_view("-DSR")[static_cast<int>(dti)];
  }
  *os << " fdiffs=";
  for (int d : f.frame_diffs) {
    *os << d << ",";
  }
  *os << " cdiffs=";
  for (int d : f.chain_diffs) {
    *os << d << ",";
  }
  *os << " active=" << f.active_decode_targets << "}";
}

// Computes frame and chain diffs the same way as the RTP sender does.
class DiffCalculator {
 public:
  explicit DiffCalculator(int num_decode_targets)
      : num_decode_targets_(num_decode_targets) {}

  FrameSummary Summarize(const GenericFrameInfo& info, bool keyframe) {
    int64_t frame_id = ++frame_id_;
    if (keyframe) {
      chain_diff_calculator_.Reset(info.part_of_chain);
    }
    FrameSummary summary{.spatial_id = info.spatial_id,
                         .temporal_id = info.temporal_id,
                         .keyframe = keyframe,
                         .dtis = {info.decode_target_indications.begin(),
                                  info.decode_target_indications.end()}};
    for (int64_t base : frame_deps_calculator_.FromBuffersUsage(
             frame_id, info.encoder_buffers)) {
      summary.frame_diffs.push_back(frame_id - base);
    }
    for (int diff : chain_diff_calculator_.From(frame_id, info.part_of_chain)) {
      summary.chain_diffs.push_back(diff);
    }
    summary.active_decode_targets =
        info.active_decode_targets.to_string().substr(32 - num_decode_targets_);
    return summary;
  }

 private:
  const int num_decode_targets_;
  int64_t frame_id_ = 0;
  FrameDependenciesCalculator frame_deps_calculator_;
  ChainDiffCalculator chain_diff_calculator_;
};

// Tracks physical encoder buffer slots to verify that the physical
// `FrameEncodeSettings` match the signaled `FrameDescriptor` dependency graph
// on every frame.
class PhysicalBufferTracker {
 public:
  explicit PhysicalBufferTracker(int num_buffers) : num_buffers_(num_buffers) {}

  std::vector<int> RecordFrame(
      const VideoEncoderInterface::FrameEncodeSettings& settings) {
    const int64_t frame_id = ++frame_id_;

    if (settings.frame_type() == FrameType::kKeyframe) {
      EXPECT_THAT(settings.reference_buffers(), IsEmpty());
      slots_.clear();
    }

    std::set<int64_t> direct;
    std::set<int64_t> indirect;
    for (int ref : settings.reference_buffers()) {
      EXPECT_GE(ref, 0);
      EXPECT_LT(ref, num_buffers_);
      auto it = slots_.find(ref);
      EXPECT_NE(it, slots_.end())
          << "Frame " << frame_id << " references unpopulated buffer " << ref;
      if (it != slots_.end()) {
        direct.insert(it->second.frame_id);
        indirect.insert(it->second.dependencies.begin(),
                        it->second.dependencies.end());
      }
    }

    std::vector<int64_t> reduced;
    absl::c_set_difference(direct, indirect, std::back_inserter(reduced));
    std::vector<int> frame_diffs;
    for (int64_t dep : reduced) {
      frame_diffs.push_back(frame_id - dep);
    }

    if (settings.update_buffer().has_value()) {
      const int upd = *settings.update_buffer();
      EXPECT_GE(upd, 0);
      EXPECT_LT(upd, num_buffers_);
      slots_[upd] = {.frame_id = frame_id,
                     .dependencies = {direct.begin(), direct.end()}};
    }
    return frame_diffs;
  }

 private:
  struct Entry {
    int64_t frame_id = 0;
    std::vector<int64_t> dependencies;
  };

  const int num_buffers_;
  int64_t frame_id_ = 0;
  std::map<int, Entry> slots_;
};

FrameSummary SummarizeDescriptor(const FrameDescriptor& descriptor,
                                 bool keyframe,
                                 int num_decode_targets) {
  const FrameDependencyTemplate& deps = descriptor.frame_dependencies;
  return {.spatial_id = deps.spatial_id,
          .temporal_id = deps.temporal_id,
          .keyframe = keyframe,
          .dtis = {deps.decode_target_indications.begin(),
                   deps.decode_target_indications.end()},
          .frame_diffs = {deps.frame_diffs.begin(), deps.frame_diffs.end()},
          .chain_diffs = {deps.chain_diffs.begin(), deps.chain_diffs.end()},
          .active_decode_targets =
              std::bitset<32>(descriptor.active_decode_targets_bitmask)
                  .to_string()
                  .substr(32 - num_decode_targets)};
}

// Runs the `ScalableVideoController` oracle and the adapter side by side.
class Harness {
 public:
  Harness(ScalabilityMode mode, int num_buffers)
      : num_decode_targets_(ScalabilityModeToNumTemporalLayers(mode)),
        oracle_(CreateScalabilityStructure(mode)),
        controller_(
            ScalabilityModeReferenceStructureControllerFactory(mode).Create(
                Constraints(num_buffers))),
        oracle_diffs_(num_decode_targets_),
        physical_tracker_(num_buffers) {}

  bool valid() const { return oracle_ != nullptr && controller_ != nullptr; }

  void UpdateRates(const VideoBitrateAllocation& bitrates) {
    oracle_->OnRatesUpdated(bitrates);
    controller_->OnRatesUpdated(bitrates);
  }

  void Encode(int num_temporal_units, bool restart = false) {
    for (int i = 0; i < num_temporal_units; ++i) {
      bool force_key = restart && i == 0;
      for (const ScalableVideoController::LayerFrameConfig& config :
           oracle_->NextFrameConfig(force_key)) {
        oracle_frames_.push_back(oracle_diffs_.Summarize(
            oracle_->OnEncodeDone(config), config.IsKeyframe()));
      }
      for (const LayerFrame& frame : controller_->NextTemporalUnit(
               TemporalUnitSettings(timestamp_),
               force_key ? TemporalUnitType::kKeyframe
                         : TemporalUnitType::kRegular)) {
        std::optional<FrameDescriptor> descriptor = controller_->OnEncodeDone(
            frame.settings.spatial_id(), Success(frame.settings.frame_type()));
        ASSERT_TRUE(descriptor.has_value());
        const bool keyframe =
            frame.settings.frame_type() != FrameType::kDeltaFrame;
        FrameSummary summary =
            SummarizeDescriptor(*descriptor, keyframe, num_decode_targets_);
        std::vector<int> physical_diffs =
            physical_tracker_.RecordFrame(frame.settings);
        EXPECT_THAT(physical_diffs, ElementsAreArray(summary.frame_diffs));
        controller_frames_.push_back(std::move(summary));
      }
      timestamp_ += TimeDelta::Millis(33);
    }
  }

  ScalableVideoController& oracle() { return *oracle_; }
  ReferenceStructureController& controller() { return *controller_; }
  const std::vector<FrameSummary>& oracle_frames() const {
    return oracle_frames_;
  }
  const std::vector<FrameSummary>& controller_frames() const {
    return controller_frames_;
  }

 private:
  const int num_decode_targets_;
  std::unique_ptr<ScalableVideoController> oracle_;
  std::unique_ptr<ReferenceStructureController> controller_;
  DiffCalculator oracle_diffs_;
  PhysicalBufferTracker physical_tracker_;
  std::vector<FrameSummary> oracle_frames_;
  std::vector<FrameSummary> controller_frames_;
  Timestamp timestamp_ = Timestamp::Seconds(1);
};

struct OracleTestParams {
  ScalabilityMode mode;
  int num_buffers;
};

std::string ParamName(const testing::TestParamInfo<OracleTestParams>& info) {
  return std::string(ScalabilityModeToString(info.param.mode)) + "_" +
         std::to_string(info.param.num_buffers) + "Buffers";
}

// Minimum number of buffers for each temporal mode and 8 buffers.
std::vector<OracleTestParams> TemporalModes() {
  return {
      {.mode = ScalabilityMode::kL1T1, .num_buffers = 1},
      {.mode = ScalabilityMode::kL1T1, .num_buffers = 8},
      {.mode = ScalabilityMode::kL1T2, .num_buffers = 1},
      {.mode = ScalabilityMode::kL1T2, .num_buffers = 8},
      {.mode = ScalabilityMode::kL1T3, .num_buffers = 2},
      {.mode = ScalabilityMode::kL1T3, .num_buffers = 8},
  };
}

class ScalableVideoControllerAdapterOracleTest
    : public TestWithParam<OracleTestParams> {};

TEST_P(ScalableVideoControllerAdapterOracleTest, SameDependencyStructure) {
  Harness harness(GetParam().mode, GetParam().num_buffers);
  ASSERT_TRUE(harness.valid());
  FrameDependencyStructure structure =
      harness.controller().DependencyStructure();
  FrameDependencyStructure expected = harness.oracle().DependencyStructure();
  EXPECT_EQ(structure.num_decode_targets, expected.num_decode_targets);
  EXPECT_EQ(structure.num_chains, expected.num_chains);
  EXPECT_THAT(structure.decode_target_protected_by_chain,
              ElementsAreArray(expected.decode_target_protected_by_chain));
  EXPECT_THAT(structure.templates,
              UnorderedElementsAreArray(expected.templates));
  EXPECT_THAT(structure.resolutions, IsEmpty());
}

TEST_P(ScalableVideoControllerAdapterOracleTest, SameFramePattern) {
  Harness harness(GetParam().mode, GetParam().num_buffers);
  ASSERT_TRUE(harness.valid());
  harness.Encode(40);
  EXPECT_THAT(harness.oracle_frames(), SizeIs(Ge(40)));
  EXPECT_EQ(harness.controller_frames(), harness.oracle_frames());
}

TEST_P(ScalableVideoControllerAdapterOracleTest, SameFramePatternWithRestarts) {
  Harness harness(GetParam().mode, GetParam().num_buffers);
  ASSERT_TRUE(harness.valid());
  harness.Encode(10);
  harness.Encode(13, /*restart=*/true);
  harness.Encode(7, /*restart=*/true);
  EXPECT_EQ(harness.controller_frames(), harness.oracle_frames());
}

INSTANTIATE_TEST_SUITE_P(All,
                         ScalableVideoControllerAdapterOracleTest,
                         ValuesIn(TemporalModes()),
                         ParamName);

// L1T1 is covered separately below, since `ScalableVideoControllerNoLayering`
// does not automatically restart after being disabled whereas the adapter does.
class ScalableVideoControllerAdapterToggleTest
    : public TestWithParam<OracleTestParams> {};

TEST_P(ScalableVideoControllerAdapterToggleTest, SameFramePatternWhenToggling) {
  Harness harness(GetParam().mode, GetParam().num_buffers);
  ASSERT_TRUE(harness.valid());
  harness.Encode(9);
  harness.UpdateRates(EnableTemporalLayers(/*s0=*/1));
  harness.Encode(5);
  harness.UpdateRates(EnableTemporalLayers(/*s0=*/2));
  harness.Encode(7);
  harness.UpdateRates(EnableTemporalLayers(/*s0=*/0));
  harness.Encode(3);
  harness.UpdateRates(EnableTemporalLayers(/*s0=*/3));
  harness.Encode(9);
  EXPECT_EQ(harness.controller_frames(), harness.oracle_frames());
}

INSTANTIATE_TEST_SUITE_P(All,
                         ScalableVideoControllerAdapterToggleTest,
                         Values(OracleTestParams{ScalabilityMode::kL1T2, 1},
                                OracleTestParams{ScalabilityMode::kL1T2, 8},
                                OracleTestParams{ScalabilityMode::kL1T3, 2},
                                OracleTestParams{ScalabilityMode::kL1T3, 8}),
                         ParamName);

TEST(ScalableVideoControllerAdapterTest,
     ProducesNoFramesWhenAllLayersDisabled) {
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T1,
                                             Constraints(8));
  ASSERT_THAT(controller, NotNull());
  Timestamp ts = Timestamp::Zero();

  ASSERT_THAT(controller->NextTemporalUnit(TemporalUnitSettings(ts),
                                           TemporalUnitType::kRegular),
              SizeIs(1));
  ASSERT_TRUE(
      controller->OnEncodeDone(0, Success(FrameType::kKeyframe)).has_value());
  ts += TimeDelta::Millis(33);

  controller->OnRatesUpdated(EnableTemporalLayers(/*s0=*/0));
  EXPECT_THAT(controller->NextTemporalUnit(TemporalUnitSettings(ts),
                                           TemporalUnitType::kRegular),
              IsEmpty());
}

TEST(ScalableVideoControllerAdapterTest,
     RestartsWithKeyframeWhenReenabledAfterAllLayersDisabled) {
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T1,
                                             Constraints(8));
  ASSERT_THAT(controller, NotNull());
  Timestamp ts = Timestamp::Zero();

  ASSERT_THAT(controller->NextTemporalUnit(TemporalUnitSettings(ts),
                                           TemporalUnitType::kRegular),
              SizeIs(1));
  ASSERT_TRUE(
      controller->OnEncodeDone(0, Success(FrameType::kKeyframe)).has_value());
  ts += TimeDelta::Millis(33);

  controller->OnRatesUpdated(EnableTemporalLayers(/*s0=*/0));
  ASSERT_THAT(controller->NextTemporalUnit(TemporalUnitSettings(ts),
                                           TemporalUnitType::kRegular),
              IsEmpty());
  ts += TimeDelta::Millis(33);

  controller->OnRatesUpdated(EnableTemporalLayers(/*s0=*/1));
  std::vector<LayerFrame> resumed = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(resumed, SizeIs(1));
  EXPECT_EQ(resumed[0].settings.frame_type(), FrameType::kKeyframe);
  EXPECT_THAT(resumed[0].settings.reference_buffers(), IsEmpty());
}

TEST(ScalableVideoControllerAdapterTest, FirstFrameIsKeyframe) {
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T3,
                                             Constraints(8));
  ASSERT_THAT(controller, NotNull());
  std::vector<LayerFrame> frames = controller->NextTemporalUnit(
      TemporalUnitSettings(Timestamp::Zero()), TemporalUnitType::kRegular);
  ASSERT_THAT(frames, SizeIs(1));
  const VideoEncoderInterface::FrameEncodeSettings& settings =
      frames[0].settings;
  EXPECT_EQ(settings.frame_type(), FrameType::kKeyframe);
  EXPECT_EQ(settings.temporal_id(), 0);
  EXPECT_THAT(settings.reference_buffers(), IsEmpty());
  EXPECT_TRUE(settings.update_buffer().has_value());
}

TEST(ScalableVideoControllerAdapterTest, FailedEncodeRepeatsFrame) {
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T2,
                                             Constraints(8));
  ASSERT_THAT(controller, NotNull());
  Timestamp timestamp = Timestamp::Zero();
  auto encode = [&](const VideoEncoderInterface::EncodeResult& result) {
    std::vector<LayerFrame> frames = controller->NextTemporalUnit(
        TemporalUnitSettings(timestamp), TemporalUnitType::kRegular);
    EXPECT_THAT(frames, SizeIs(1));
    std::optional<FrameDescriptor> info =
        controller->OnEncodeDone(/*spatial_id=*/0, result);
    EXPECT_EQ(
        info.has_value(),
        std::holds_alternative<VideoEncoderInterface::EncodedData>(result));
    timestamp += TimeDelta::Millis(33);
    return std::move(frames[0].settings);
  };
  encode(Success(FrameType::kKeyframe));
  encode(Success(FrameType::kDeltaFrame));
  VideoEncoderInterface::FrameEncodeSettings failed =
      encode(VideoEncoderInterface::EncodingError());
  VideoEncoderInterface::FrameEncodeSettings retry =
      encode(Success(FrameType::kDeltaFrame));
  EXPECT_EQ(failed.temporal_id(), 0);
  EXPECT_EQ(retry.temporal_id(), 0);
  EXPECT_EQ(retry.frame_type(), FrameType::kDeltaFrame);
  EXPECT_THAT(retry.reference_buffers(),
              ElementsAreArray(failed.reference_buffers()));
  EXPECT_EQ(retry.update_buffer(), failed.update_buffer());
}

TEST(ScalableVideoControllerAdapterTest,
     RollbackAllowedWhenSpareBufferAvailable) {
  // With 2 buffers for L1T1, a spare buffer is available so T0 delta frames do
  // not overwrite the previous T0 buffer in place.
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T1,
                                             Constraints(2));
  ASSERT_THAT(controller, NotNull());
  Timestamp timestamp = Timestamp::Zero();
  for (int i = 0; i < 3; ++i) {
    std::vector<LayerFrame> frames = controller->NextTemporalUnit(
        TemporalUnitSettings(timestamp), TemporalUnitType::kRegular);
    ASSERT_THAT(frames, SizeIs(1));
    EXPECT_TRUE(frames[0].rollback_allowed);
    ASSERT_TRUE(controller
                    ->OnEncodeDone(/*spatial_id=*/0,
                                   Success(frames[0].settings.frame_type()))
                    .has_value());
    timestamp += TimeDelta::Millis(33);
  }
}

TEST(ScalableVideoControllerAdapterTest,
     RollbackAllowedForNonUpdatingFrameWithoutSpareBuffer) {
  // With 1 buffer for L1T2, neither the initial keyframe nor a non-updating T1
  // delta frame overwrites an existing tracked buffer.
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T2,
                                             Constraints(1));
  ASSERT_THAT(controller, NotNull());
  Timestamp timestamp = Timestamp::Zero();

  std::vector<LayerFrame> key_frames = controller->NextTemporalUnit(
      TemporalUnitSettings(timestamp), TemporalUnitType::kRegular);
  ASSERT_THAT(key_frames, SizeIs(1));
  EXPECT_TRUE(key_frames[0].rollback_allowed);
  ASSERT_TRUE(controller
                  ->OnEncodeDone(/*spatial_id=*/0,
                                 Success(key_frames[0].settings.frame_type()))
                  .has_value());
  timestamp += TimeDelta::Millis(33);

  std::vector<LayerFrame> t1_frames = controller->NextTemporalUnit(
      TemporalUnitSettings(timestamp), TemporalUnitType::kRegular);
  ASSERT_THAT(t1_frames, SizeIs(1));
  EXPECT_EQ(t1_frames[0].settings.temporal_id(), 1);
  EXPECT_FALSE(t1_frames[0].settings.update_buffer().has_value());
  EXPECT_TRUE(t1_frames[0].rollback_allowed);
}

TEST(ScalableVideoControllerAdapterTest,
     RollbackDisallowedWhenOverwritingBufferInPlace) {
  // With only 1 buffer for L1T1, a T0 delta frame overwrites the sole tracked
  // buffer in place and cannot be rolled back.
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T1,
                                             Constraints(1));
  ASSERT_THAT(controller, NotNull());
  Timestamp timestamp = Timestamp::Zero();

  std::vector<LayerFrame> key_frames = controller->NextTemporalUnit(
      TemporalUnitSettings(timestamp), TemporalUnitType::kRegular);
  ASSERT_THAT(key_frames, SizeIs(1));
  ASSERT_TRUE(controller
                  ->OnEncodeDone(/*spatial_id=*/0,
                                 Success(key_frames[0].settings.frame_type()))
                  .has_value());
  timestamp += TimeDelta::Millis(33);

  std::vector<LayerFrame> delta_frames = controller->NextTemporalUnit(
      TemporalUnitSettings(timestamp), TemporalUnitType::kRegular);
  ASSERT_THAT(delta_frames, SizeIs(1));
  EXPECT_EQ(delta_frames[0].settings.frame_type(), FrameType::kDeltaFrame);
  EXPECT_FALSE(delta_frames[0].rollback_allowed);
}

TEST(ScalableVideoControllerAdapterTest,
     InPlaceEncodeFailureRecoversWithKeyframe) {
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T1,
                                             Constraints(1));
  ASSERT_THAT(controller, NotNull());
  Timestamp timestamp = Timestamp::Zero();

  std::vector<LayerFrame> frames = controller->NextTemporalUnit(
      TemporalUnitSettings(timestamp), TemporalUnitType::kRegular);
  ASSERT_THAT(frames, SizeIs(1));
  EXPECT_EQ(frames[0].settings.frame_type(), FrameType::kKeyframe);
  EXPECT_TRUE(
      controller->OnEncodeDone(/*spatial_id=*/0, Success(FrameType::kKeyframe))
          .has_value());
  timestamp += TimeDelta::Millis(33);

  // With a single buffer, the delta frame updates in place
  // (`!rollback_allowed`) and an encode failure invalidates the only reference
  // buffer.
  frames = controller->NextTemporalUnit(TemporalUnitSettings(timestamp),
                                        TemporalUnitType::kRegular);
  ASSERT_THAT(frames, SizeIs(1));
  EXPECT_EQ(frames[0].settings.frame_type(), FrameType::kDeltaFrame);
  EXPECT_FALSE(frames[0].rollback_allowed);
  EXPECT_EQ(controller->OnEncodeDone(/*spatial_id=*/0,
                                     VideoEncoderInterface::EncodingError()),
            std::nullopt);
  timestamp += TimeDelta::Millis(33);

  frames = controller->NextTemporalUnit(TemporalUnitSettings(timestamp),
                                        TemporalUnitType::kRegular);
  ASSERT_THAT(frames, SizeIs(1));
  EXPECT_EQ(frames[0].settings.frame_type(), FrameType::kKeyframe);
  EXPECT_THAT(frames[0].settings.reference_buffers(), IsEmpty());
  EXPECT_TRUE(
      controller->OnEncodeDone(/*spatial_id=*/0, Success(FrameType::kKeyframe))
          .has_value());
}

TEST(ScalableVideoControllerAdapterTest,
     SingleLayerUnsolicitedKeyframeOnUpdatingT0ContinuesCleanly) {
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T1,
                                             Constraints(2));
  ASSERT_THAT(controller, NotNull());
  Timestamp ts = Timestamp::Zero();

  std::vector<LayerFrame> f0 = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(f0, SizeIs(1));
  std::optional<FrameDescriptor> desc0 =
      controller->OnEncodeDone(0, Success(FrameType::kKeyframe));
  ASSERT_TRUE(desc0.has_value());
  ts += TimeDelta::Millis(33);

  // Frame 1: planned as T0 delta using spare buffer (superseding f0's buffer),
  // but encoder emits an unsolicited keyframe.
  std::vector<LayerFrame> f1 = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(f1, SizeIs(1));
  EXPECT_EQ(f1[0].settings.frame_type(), FrameType::kDeltaFrame);
  ASSERT_TRUE(f1[0].settings.update_buffer().has_value());
  const int keyframe_slot = *f1[0].settings.update_buffer();
  std::optional<FrameDescriptor> desc1 =
      controller->OnEncodeDone(0, Success(FrameType::kKeyframe));
  ASSERT_TRUE(desc1.has_value());
  EXPECT_THAT(desc1->frame_dependencies.frame_diffs, IsEmpty());
  EXPECT_THAT(desc1->frame_dependencies.chain_diffs, ElementsAre(0));
  EXPECT_EQ(desc1->active_decode_targets_bitmask, 0b1u);
  ts += TimeDelta::Millis(33);

  // Frame 2: delta referencing the unsolicited keyframe's physical slot, with
  // the superseded f0 slot freed and available as a spare again.
  std::vector<LayerFrame> f2 = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(f2, SizeIs(1));
  EXPECT_EQ(f2[0].settings.frame_type(), FrameType::kDeltaFrame);
  EXPECT_TRUE(f2[0].rollback_allowed);
  EXPECT_THAT(f2[0].settings.reference_buffers(), ElementsAre(keyframe_slot));
  std::optional<FrameDescriptor> desc2 =
      controller->OnEncodeDone(0, Success(FrameType::kDeltaFrame));
  ASSERT_TRUE(desc2.has_value());
  EXPECT_THAT(desc2->frame_dependencies.frame_diffs, ElementsAre(1));
  EXPECT_THAT(desc2->frame_dependencies.chain_diffs, ElementsAre(1));
}

TEST(ScalableVideoControllerAdapterTest,
     SingleLayerUnsolicitedKeyframeOnUpdatingT1ResetsPatternAndContinues) {
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T3,
                                             Constraints(8));
  ASSERT_THAT(controller, NotNull());
  Timestamp ts = Timestamp::Zero();

  // Frame 0 (Key T0) and Frame 1 (Delta T2A).
  std::vector<LayerFrame> f0 = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(f0, SizeIs(1));
  ASSERT_TRUE(
      controller->OnEncodeDone(0, Success(FrameType::kKeyframe)).has_value());
  ts += TimeDelta::Millis(33);

  std::vector<LayerFrame> f1 = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(f1, SizeIs(1));
  ASSERT_TRUE(
      controller->OnEncodeDone(0, Success(FrameType::kDeltaFrame)).has_value());
  ts += TimeDelta::Millis(33);

  // Frame 2: planned as T1 (updating a physical buffer), but encoder emits an
  // unsolicited keyframe.
  std::vector<LayerFrame> f2 = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(f2, SizeIs(1));
  EXPECT_EQ(f2[0].settings.temporal_id(), 1);
  ASSERT_TRUE(f2[0].settings.update_buffer().has_value());
  const int keyframe_slot = *f2[0].settings.update_buffer();
  std::optional<FrameDescriptor> desc2 =
      controller->OnEncodeDone(0, Success(FrameType::kKeyframe));
  ASSERT_TRUE(desc2.has_value());
  EXPECT_EQ(desc2->frame_dependencies.temporal_id, 0);
  EXPECT_THAT(desc2->frame_dependencies.frame_diffs, IsEmpty());
  EXPECT_THAT(desc2->frame_dependencies.chain_diffs, ElementsAre(0));
  EXPECT_THAT(desc2->frame_dependencies.decode_target_indications,
              ElementsAre(DecodeTargetIndication::kSwitch,
                          DecodeTargetIndication::kSwitch,
                          DecodeTargetIndication::kSwitch));
  EXPECT_EQ(desc2->active_decode_targets_bitmask, 0b111u);
  ts += TimeDelta::Millis(33);

  // Next TU resumes cleanly from the reset pattern (T2A) referencing the
  // physical slot populated by the unsolicited keyframe.
  std::vector<LayerFrame> f3 = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(f3, SizeIs(1));
  EXPECT_EQ(f3[0].settings.frame_type(), FrameType::kDeltaFrame);
  EXPECT_EQ(f3[0].settings.temporal_id(), 2);
  EXPECT_THAT(f3[0].settings.reference_buffers(), ElementsAre(keyframe_slot));
  std::optional<FrameDescriptor> desc3 =
      controller->OnEncodeDone(0, Success(FrameType::kDeltaFrame));
  ASSERT_TRUE(desc3.has_value());
  EXPECT_THAT(desc3->frame_dependencies.frame_diffs, ElementsAre(1));
  EXPECT_THAT(desc3->frame_dependencies.chain_diffs, ElementsAre(1));
}

TEST(ScalableVideoControllerAdapterTest,
     SingleLayerUnsolicitedKeyframeWithoutUpdateBufferForcesNextKeyframe) {
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T3,
                                             Constraints(8));
  ASSERT_THAT(controller, NotNull());
  Timestamp ts = Timestamp::Zero();

  std::vector<LayerFrame> f0 = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(f0, SizeIs(1));
  ASSERT_TRUE(
      controller->OnEncodeDone(0, Success(FrameType::kKeyframe)).has_value());
  ts += TimeDelta::Millis(33);

  // Frame 1 (T2A) has no `update_buffer`, and encoder emits an unsolicited
  // keyframe.
  std::vector<LayerFrame> f1 = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(f1, SizeIs(1));
  EXPECT_EQ(f1[0].settings.temporal_id(), 2);
  EXPECT_FALSE(f1[0].settings.update_buffer().has_value());
  std::optional<FrameDescriptor> desc1 =
      controller->OnEncodeDone(0, Success(FrameType::kKeyframe));
  ASSERT_TRUE(desc1.has_value());
  EXPECT_EQ(desc1->frame_dependencies.temporal_id, 0);
  EXPECT_THAT(desc1->frame_dependencies.frame_diffs, IsEmpty());
  EXPECT_THAT(desc1->frame_dependencies.chain_diffs, ElementsAre(0));
  EXPECT_THAT(desc1->frame_dependencies.decode_target_indications,
              ElementsAre(DecodeTargetIndication::kSwitch,
                          DecodeTargetIndication::kSwitch,
                          DecodeTargetIndication::kSwitch));
  EXPECT_EQ(desc1->active_decode_targets_bitmask, 0b111u);
  ts += TimeDelta::Millis(33);

  // Because the unsolicited keyframe had no tracked `update_buffer`, the next
  // TU must plan an explicit keyframe with `update_buffer`.
  std::vector<LayerFrame> f2 = controller->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(f2, SizeIs(1));
  EXPECT_EQ(f2[0].settings.frame_type(), FrameType::kKeyframe);
  EXPECT_THAT(f2[0].settings.reference_buffers(), IsEmpty());
  EXPECT_TRUE(f2[0].settings.update_buffer().has_value());
  std::optional<FrameDescriptor> desc2 =
      controller->OnEncodeDone(0, Success(FrameType::kKeyframe));
  ASSERT_TRUE(desc2.has_value());
  EXPECT_THAT(desc2->frame_dependencies.frame_diffs, IsEmpty());
  EXPECT_THAT(desc2->frame_dependencies.chain_diffs, ElementsAre(0));
}

TEST(ScalableVideoControllerAdapterTest,
     MismatchedKeyframeTypeIsErrorAndForcesRestart) {
  std::unique_ptr<ReferenceStructureController> single =
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T1,
                                             Constraints(8));
  ASSERT_THAT(single, NotNull());
  Timestamp ts = Timestamp::Zero();

  std::vector<LayerFrame> key_tu = single->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(key_tu, SizeIs(1));
  EXPECT_EQ(key_tu[0].settings.frame_type(), FrameType::kKeyframe);
  EXPECT_EQ(single->OnEncodeDone(0, Success(FrameType::kDeltaFrame)),
            std::nullopt);
  ts += TimeDelta::Millis(33);

  std::vector<LayerFrame> retry_key = single->NextTemporalUnit(
      TemporalUnitSettings(ts), TemporalUnitType::kRegular);
  ASSERT_THAT(retry_key, SizeIs(1));
  EXPECT_EQ(retry_key[0].settings.frame_type(), FrameType::kKeyframe);
  EXPECT_TRUE(
      single->OnEncodeDone(0, Success(FrameType::kKeyframe)).has_value());
}

TEST(ScalableVideoControllerAdapterTest, RejectsNullController) {
  EXPECT_THAT(
      ScalableVideoControllerAdapter::Create(
          std::unique_ptr<ScalableVideoController>(nullptr), Constraints(8)),
      IsNull());
}

TEST(ScalableVideoControllerAdapterTest,
     AdaptsDirectlyConstructedScalableVideoController) {
  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(
          CreateScalabilityStructure(ScalabilityMode::kL1T2), Constraints(8));
  ASSERT_THAT(controller, NotNull());
  EXPECT_EQ(controller->num_spatial_layers(), 1);
  std::vector<LayerFrame> frames = controller->NextTemporalUnit(
      TemporalUnitSettings(Timestamp::Zero()), TemporalUnitType::kRegular);
  ASSERT_THAT(frames, SizeIs(1));
  EXPECT_EQ(frames[0].settings.frame_type(), FrameType::kKeyframe);
}

TEST(ScalableVideoControllerAdapterTest, RejectsMultiSpatialLayerSvcMode) {
  PredictionConstraints constraints = Constraints(8);
  constraints.set_max_spatial_layers(3);
  constraints.set_supported_frame_types(
      {FrameType::kKeyframe, FrameType::kStartFrame, FrameType::kDeltaFrame});
  EXPECT_THAT(ScalableVideoControllerAdapter::Create(ScalabilityMode::kL2T1,
                                                     constraints),
              IsNull());
}

TEST(ScalableVideoControllerAdapterTest, RejectsSimulcastMode) {
  PredictionConstraints constraints = Constraints(8);
  constraints.set_max_spatial_layers(3);
  constraints.set_supported_frame_types(
      {FrameType::kKeyframe, FrameType::kStartFrame, FrameType::kDeltaFrame});
  EXPECT_THAT(ScalableVideoControllerAdapter::Create(ScalabilityMode::kS2T1,
                                                     constraints),
              IsNull());
}

TEST(ScalableVideoControllerAdapterTest, RejectsTooFewBuffers) {
  EXPECT_THAT(ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T3,
                                                     Constraints(1)),
              IsNull());
}

TEST(ScalableVideoControllerAdapterTest, RejectsTooManyTemporalLayers) {
  PredictionConstraints constraints = Constraints(8);
  constraints.set_max_temporal_layers(2);
  EXPECT_THAT(ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T3,
                                                     constraints),
              IsNull());
}

TEST(ScalableVideoControllerAdapterTest, RejectsMissingKeyframeSupport) {
  PredictionConstraints no_key = Constraints(8);
  no_key.set_supported_frame_types({FrameType::kDeltaFrame});
  EXPECT_THAT(
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T1, no_key),
      IsNull());
}

TEST(ScalableVideoControllerAdapterTest, RejectsMissingDeltaFrameSupport) {
  PredictionConstraints no_delta = Constraints(8);
  no_delta.set_supported_frame_types({FrameType::kKeyframe});
  EXPECT_THAT(
      ScalableVideoControllerAdapter::Create(ScalabilityMode::kL1T1, no_delta),
      IsNull());
}

TEST(ScalableVideoControllerAdapterTest,
     RejectsCustomControllerExceedingMaxTemporalStreams) {
  class TooManyTemporalLayersController final : public ScalableVideoController {
   public:
    StreamLayersConfig StreamConfig() const override {
      return {.num_spatial_layers = 1,
              .num_temporal_layers = static_cast<int>(kMaxTemporalStreams) + 1,
              .uses_reference_scaling = false};
    }
    FrameDependencyStructure DependencyStructure() const override { return {}; }
    void OnRatesUpdated(const VideoBitrateAllocation&) override {}
    std::vector<LayerFrameConfig> NextFrameConfig(bool) override { return {}; }
    GenericFrameInfo OnEncodeDone(const LayerFrameConfig&) override {
      return {};
    }
  };

  PredictionConstraints constraints = Constraints(8);
  constraints.set_max_temporal_layers(static_cast<int>(kMaxTemporalStreams) +
                                      1);
  EXPECT_THAT(
      ScalableVideoControllerAdapter::Create(
          std::make_unique<TooManyTemporalLayersController>(), constraints),
      IsNull());
}

TEST(ScalableVideoControllerAdapterTest,
     SupportsMoreThanMaxEncoderBuffersLogicalAndPhysicalSlots) {
  constexpr int kNumBuffers = 16;

  // Custom controller populating logical buffers 0..15 and then referencing
  // buffers above `kMaxEncoderBuffers` (e.g. for codecs like AV2 with 16
  // slots).
  class SixteenBufferController final : public ScalableVideoController {
   public:
    StreamLayersConfig StreamConfig() const override {
      return {.num_spatial_layers = 1,
              .num_temporal_layers = 1,
              .uses_reference_scaling = false};
    }

    FrameDependencyStructure DependencyStructure() const override {
      FrameDependencyStructure structure;
      structure.num_decode_targets = 1;
      structure.num_chains = 1;
      structure.decode_target_protected_by_chain = {0};
      structure.templates.push_back(
          FrameDependencyTemplate().Dtis("S").ChainDiffs({0}));
      structure.templates.push_back(
          FrameDependencyTemplate().Dtis("S").FrameDiffs({1}).ChainDiffs({1}));
      structure.templates.push_back(
          FrameDependencyTemplate().Dtis("S").FrameDiffs({1, 6}).ChainDiffs(
              {1}));
      return structure;
    }

    void OnRatesUpdated(const VideoBitrateAllocation&) override {}

    std::vector<LayerFrameConfig> NextFrameConfig(bool restart) override {
      if (restart) {
        next_index_ = 0;
      }
      LayerFrameConfig cfg;
      cfg.Id(next_index_).S(0).T(0);
      if (next_index_ == 0) {
        cfg.Keyframe().Update(0);
      } else if (next_index_ < kNumBuffers) {
        cfg.Reference(next_index_ - 1).Update(next_index_);
      } else {
        cfg.Reference(kNumBuffers - 1)
            .Reference(kNumBuffers - 6)
            .Update(kNumBuffers - 1);
      }
      ++next_index_;
      return {cfg};
    }

    GenericFrameInfo OnEncodeDone(const LayerFrameConfig& config) override {
      GenericFrameInfo info;
      info.spatial_id = 0;
      info.temporal_id = 0;
      info.encoder_buffers = config.Buffers();
      info.decode_target_indications = {DecodeTargetIndication::kSwitch};
      info.part_of_chain = {true};
      info.active_decode_targets = 0b1u;
      return info;
    }

   private:
    int next_index_ = 0;
  };

  std::unique_ptr<ReferenceStructureController> controller =
      ScalableVideoControllerAdapter::Create(
          std::make_unique<SixteenBufferController>(),
          Constraints(kNumBuffers));
  ASSERT_THAT(controller, NotNull());

  PhysicalBufferTracker tracker(kNumBuffers);
  Timestamp ts = Timestamp::Zero();
  std::set<int> used_physical_slots;
  for (int i = 0; i <= kNumBuffers; ++i) {
    std::vector<LayerFrame> frames = controller->NextTemporalUnit(
        TemporalUnitSettings(ts), TemporalUnitType::kRegular);
    ASSERT_THAT(frames, SizeIs(1)) << "Frame " << i;
    ASSERT_TRUE(frames[0].settings.update_buffer().has_value());
    used_physical_slots.insert(*frames[0].settings.update_buffer());
    std::optional<FrameDescriptor> desc = controller->OnEncodeDone(
        /*spatial_id=*/0, Success(frames[0].settings.frame_type()));
    ASSERT_TRUE(desc.has_value()) << "Frame " << i;
    std::vector<int> physical_diffs = tracker.RecordFrame(frames[0].settings);
    EXPECT_THAT(physical_diffs,
                UnorderedElementsAreArray(desc->frame_dependencies.frame_diffs))
        << "Frame " << i;
    if (i == kNumBuffers) {
      EXPECT_THAT(desc->frame_dependencies.frame_diffs,
                  UnorderedElementsAreArray(std::vector<int>{1, 6}));
    }
    ts += TimeDelta::Millis(33);
  }
  EXPECT_THAT(used_physical_slots, SizeIs(kNumBuffers));
}

}  // namespace
}  // namespace webrtc
