/*
 *  Copyright 2018 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "video/video_send_stream_impl.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "api/call/bitrate_allocation.h"
#include "api/environment/environment.h"
#include "api/environment/environment_factory.h"
#include "api/field_trials.h"
#include "api/field_trials_view.h"
#include "api/rtc_event_log/rtc_event_log.h"
#include "api/rtp_header_extension_id.h"
#include "api/rtp_parameters.h"
#include "api/task_queue/task_queue_base.h"
#include "api/task_queue/task_queue_factory.h"
#include "api/units/data_rate.h"
#include "api/units/time_delta.h"
#include "api/units/timestamp.h"
#include "api/video/encoded_image.h"
#include "api/video/video_codec_type.h"
#include "api/video/video_frame_type.h"
#include "api/video/video_layers_allocation.h"
#include "api/video_codecs/spatial_layer.h"
#include "api/video_codecs/video_encoder.h"
#include "call/bitrate_allocator.h"
#include "call/retired_queue_tracker.h"
#include "call/rtp_config.h"
#include "call/rtp_transport_controller_send_interface.h"
#include "call/rtp_video_sender_interface.h"
#include "call/test/mock_bitrate_allocator.h"
#include "call/test/mock_rtp_transport_controller_send.h"
#include "call/video_send_stream.h"
#include "modules/pacing/pacing_controller.h"
#include "modules/pacing/packet_router.h"
#include "modules/rtp_rtcp/include/rtp_rtcp_defines.h"
#include "modules/rtp_rtcp/source/rtp_sequence_number_map.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "rtc_base/experiments/alr_experiment.h"
#include "test/create_test_environment.h"
#include "test/create_test_field_trials.h"
#include "test/frame_forwarder.h"
#include "test/gmock.h"
#include "test/gtest.h"
#include "test/mock_transport.h"
#include "test/time_controller/simulated_time_controller.h"
#include "video/config/video_encoder_config.h"
#include "video/send_delay_stats.h"
#include "video/send_statistics_proxy.h"
#include "video/test/mock_video_stream_encoder.h"
#include "video/video_stream_encoder_interface.h"

namespace webrtc {

bool operator==(const BitrateAllocationUpdate& a,
                const BitrateAllocationUpdate& b) {
  return a.target_bitrate == b.target_bitrate &&
         a.round_trip_time == b.round_trip_time &&
         a.packet_loss_ratio == b.packet_loss_ratio;
}

namespace internal {
namespace {
using ::testing::_;
using ::testing::AllOf;
using ::testing::AnyNumber;
using ::testing::ByMove;
using ::testing::ElementsAreArray;
using ::testing::Eq;
using ::testing::Field;
using ::testing::InSequence;
using ::testing::IsNull;
using ::testing::Mock;
using ::testing::MockFunction;
using ::testing::NiceMock;
using ::testing::Pointee;
using ::testing::Return;
using ::testing::SaveArg;
using ::testing::Sequence;
using ::testing::SizeIs;
using ::testing::WithArg;

constexpr Timestamp kPostTime = Timestamp::Seconds(1000);

constexpr int64_t kDefaultInitialBitrateBps = 333000;
constexpr double kDefaultBitratePriority = 0.5;

class MockFrameForwarder : public test::FrameForwarder {
 public:
  MOCK_METHOD(void, RequestRefreshFrame, (), (override));
};

class MockRtpVideoSender : public RtpVideoSenderInterface {
 public:
  MOCK_METHOD(void, SetSending, (bool sending), (override));
  MOCK_METHOD(bool, IsActive, (), (override));
  MOCK_METHOD(void, SetIncludeOverhead, (), (override));
  MOCK_METHOD(void, OnNetworkAvailability, (bool), (override));
  MOCK_METHOD((std::map<uint32_t, RtpState>),
              GetRtpStates,
              (),
              (const, override));
  MOCK_METHOD((std::map<uint32_t, RtpPayloadState>),
              GetRtpPayloadStates,
              (),
              (const, override));
  MOCK_METHOD(void, DeliverRtcp, (std::span<const uint8_t>), (override));
  MOCK_METHOD(void,
              OnVideoLayersAllocationUpdated,
              (const VideoLayersAllocation&),
              (override));
  MOCK_METHOD(EncodedImageCallback::Result,
              OnEncodedImage,
              (const EncodedImage&, const CodecSpecificInfo*),
              (override));
  MOCK_METHOD(void,
              OnFrameDropped,
              (uint32_t rtp_timestamp,
               int spatial_id,
               bool is_end_of_temporal_unit),
              (override));
  MOCK_METHOD(void,
              OnBitrateUpdated,
              (BitrateAllocationUpdate, int),
              (override));
  MOCK_METHOD(uint32_t, GetPayloadBitrateBps, (), (const, override));
  MOCK_METHOD(uint32_t, GetProtectionBitrateBps, (), (const, override));
  MOCK_METHOD(void, SetEncodingData, (size_t, size_t, size_t), (override));
  MOCK_METHOD(void, SetCsrcs, (std::span<const uint32_t> csrcs), (override));
  MOCK_METHOD(std::vector<RtpSequenceNumberMap::Info>,
              GetSentRtpPacketInfos,
              (uint32_t ssrc, std::span<const uint16_t> sequence_numbers),
              (const, override));
  MOCK_METHOD(std::vector<uint32_t>,
              GetRtpTimestampOffsets,
              (),
              (const, override));

  MOCK_METHOD(void, SetFecAllowed, (bool fec_allowed), (override));
};

BitrateAllocationUpdate CreateAllocation(int bitrate_bps) {
  BitrateAllocationUpdate update;
  update.target_bitrate = DataRate::BitsPerSec(bitrate_bps);
  update.packet_loss_ratio = 0;
  update.round_trip_time = TimeDelta::Zero();
  return update;
}

}  // namespace

class VideoSendStreamImplTest : public ::testing::Test {
 protected:
  VideoSendStreamImplTest()
      : time_controller_(Timestamp::Seconds(1000)),
        field_trials_(CreateTestFieldTrials()),
        env_(CreateTestEnvironment({.field_trials = &field_trials_,
                                    .time = time_controller_.GetClock()})),
        config_(&transport_),
        send_delay_stats_(time_controller_.GetClock()),
        stats_proxy_(env_,
                     config_,
                     VideoEncoderConfig::ContentType::kRealtimeVideo) {
    config_.rtp.ssrcs.push_back(8080);
    config_.rtp.payload_type = 1;

    EXPECT_CALL(transport_controller_, packet_router())
        .WillRepeatedly(Return(&packet_router_));
    EXPECT_CALL(transport_controller_, CreateRtpVideoSender)
        .WillRepeatedly(Return(&rtp_video_sender_));
    ON_CALL(rtp_video_sender_, IsActive()).WillByDefault([&]() {
      return rtp_sending_;
    });
    ON_CALL(rtp_video_sender_, SetSending)
        .WillByDefault(SaveArg<0>(&rtp_sending_));
    ON_CALL(rtp_video_sender_, GetRtpTimestampOffsets()).WillByDefault([&]() {
      return std::vector<uint32_t>(config_.rtp.ssrcs.size(), 0);
    });
  }
  ~VideoSendStreamImplTest() override {}

  VideoEncoderConfig TestVideoEncoderConfig(
      VideoEncoderConfig::ContentType content_type =
          VideoEncoderConfig::ContentType::kRealtimeVideo,
      int initial_encoder_max_bitrate = kDefaultInitialBitrateBps,
      double initial_encoder_bitrate_priority = kDefaultBitratePriority) {
    VideoEncoderConfig encoder_config;
    encoder_config.max_bitrate_bps = initial_encoder_max_bitrate;
    encoder_config.bitrate_priority = initial_encoder_bitrate_priority;
    encoder_config.content_type = content_type;
    encoder_config.simulcast_layers.push_back(VideoStream());
    encoder_config.simulcast_layers.back().active = true;
    encoder_config.simulcast_layers.back().bitrate_priority = 1.0;
    encoder_config.simulcast_layers.back().width = 640;
    encoder_config.simulcast_layers.back().height = 360;
    return encoder_config;
  }

  std::unique_ptr<VideoSendStreamImpl> CreateVideoSendStreamImpl(
      VideoEncoderConfig encoder_config,
      const FieldTrialsView* field_trials = nullptr,
      std::optional<RetiredQueueTracker::Retiring> retiring_encoders =
          std::nullopt) {
    EXPECT_CALL(bitrate_allocator_, GetStartBitrate).WillOnce(Return(123000));

    std::map<uint32_t, RtpState> suspended_ssrcs;
    std::map<uint32_t, RtpPayloadState> suspended_payload_states;

    std::unique_ptr<NiceMock<MockVideoStreamEncoder>> video_stream_encoder =
        std::make_unique<NiceMock<MockVideoStreamEncoder>>();
    video_stream_encoder_ = video_stream_encoder.get();

    auto ret = std::make_unique<VideoSendStreamImpl>(
        CreateEnvironment(field_trials ? field_trials : &field_trials_,
                          time_controller_.GetClock(),
                          time_controller_.GetTaskQueueFactory()),
        /*num_cpu_cores=*/1,
        /*call_stats=*/nullptr, &transport_controller_,
        /*metronome=*/nullptr, &bitrate_allocator_, &send_delay_stats_,
        config_.Copy(), std::move(encoder_config), suspended_ssrcs,
        suspended_payload_states,
        /*fec_controller=*/nullptr,
        /*encoder_switch_request_callback=*/nullptr, retiring_encoders,
        std::move(video_stream_encoder));

    // The call to GetStartBitrate() executes asynchronously on the tq.
    // Ensure all tasks get to run.
    time_controller_.AdvanceTime(TimeDelta::Zero());
    testing::Mock::VerifyAndClearExpectations(&bitrate_allocator_);

    return ret;
  }

  FieldTrials SetFieldTrial(absl::string_view key, absl::string_view value) {
    FieldTrials copy(field_trials_);
    copy.Set(key, value);
    return copy;
  }

 protected:
  GlobalSimulatedTimeController time_controller_;
  FieldTrials field_trials_;
  Environment env_;
  NiceMock<MockTransport> transport_;
  NiceMock<MockRtpTransportControllerSend> transport_controller_;
  NiceMock<MockBitrateAllocator> bitrate_allocator_;
  NiceMock<MockVideoStreamEncoder>* video_stream_encoder_ = nullptr;
  NiceMock<MockRtpVideoSender> rtp_video_sender_;
  bool rtp_sending_ = false;

  RtcEventLogNull event_log_;
  VideoSendStream::Config config_;
  SendDelayStats send_delay_stats_;
  SendStatisticsProxy stats_proxy_;
  PacketRouter packet_router_;
};

TEST_F(VideoSendStreamImplTest,
       NotRegistersAsBitrateObserverOnStartIfNoActiveEncodings) {
  VideoEncoderConfig encoder_config = TestVideoEncoderConfig();
  encoder_config.simulcast_layers[0].active = false;
  auto vss_impl = CreateVideoSendStreamImpl(std::move(encoder_config));
  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _)).Times(0);
  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).Times(0);

  vss_impl->Start();
  time_controller_.AdvanceTime(TimeDelta::Zero());
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       RegistersAsBitrateObserverOnStartIfHasActiveEncodings) {
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());

  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _));
  vss_impl->Start();
  time_controller_.AdvanceTime(TimeDelta::Zero());

  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).Times(1);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       DeRegistersAsBitrateObserverIfNoActiveEncodings) {
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());
  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _));
  vss_impl->Start();
  time_controller_.AdvanceTime(TimeDelta::Zero());

  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).Times(1);
  VideoEncoderConfig no_active_encodings = TestVideoEncoderConfig();
  no_active_encodings.simulcast_layers[0].active = false;

  vss_impl->ReconfigureVideoEncoder(std::move(no_active_encodings));

  time_controller_.AdvanceTime(TimeDelta::Zero());
  ::testing::Mock::VerifyAndClearExpectations(&bitrate_allocator_);

  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       MaxBitrateCorrectIfActiveEncodingUpdatedAfterCreation) {
  VideoEncoderConfig one_active_encoding = TestVideoEncoderConfig();
  ASSERT_THAT(one_active_encoding.simulcast_layers, SizeIs(1));
  one_active_encoding.max_bitrate_bps = 2'500'000;
  one_active_encoding.simulcast_layers[0].max_bitrate_bps = 2'000'000;
  VideoEncoderConfig no_active_encodings = one_active_encoding.Copy();
  no_active_encodings.simulcast_layers[0].active = false;
  auto vss_impl = CreateVideoSendStreamImpl(no_active_encodings.Copy());

  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          no_active_encodings.simulcast_layers, false,
          VideoEncoderConfig::ContentType::kRealtimeVideo,
          /*min_transmit_bitrate_bps*/ 30000);
  time_controller_.AdvanceTime(TimeDelta::Zero());

  Sequence s;
  // Expect zero max bitrate before the encoder has notified about the actual
  // send streams.
  EXPECT_CALL(
      bitrate_allocator_,
      AddObserver(vss_impl.get(),
                  Field(&MediaStreamAllocationConfig::max_bitrate_bps, Eq(0))))
      .InSequence(s);

  // Expect the sum of active encodings as max needed bitrate after
  // ->OnEncoderConfigurationChanged.
  EXPECT_CALL(
      bitrate_allocator_,
      AddObserver(
          vss_impl.get(),
          Field(&MediaStreamAllocationConfig::max_bitrate_bps,
                Eq(one_active_encoding.simulcast_layers[0].max_bitrate_bps))))
      .InSequence(s);
  vss_impl->Start();
  // Enable encoding of a stream.
  vss_impl->ReconfigureVideoEncoder(one_active_encoding.Copy());
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          one_active_encoding.simulcast_layers, false,
          VideoEncoderConfig::ContentType::kRealtimeVideo,
          /*min_transmit_bitrate_bps*/ 30000);
  time_controller_.AdvanceTime(TimeDelta::Zero());

  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).InSequence(s);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       MaxBitrateFromGlobalConfigIfSimulcastLayersMissingBitrate) {
  VideoEncoderConfig encoder_config = TestVideoEncoderConfig();
  ASSERT_THAT(encoder_config.simulcast_layers, SizeIs(1));
  encoder_config.max_bitrate_bps = 2500000;
  encoder_config.simulcast_layers[0].max_bitrate_bps = 0;

  auto vss_impl = CreateVideoSendStreamImpl(encoder_config.Copy());

  Sequence s;
  // Expect global max bitrate before the encoder has notified about the stream.
  EXPECT_CALL(bitrate_allocator_,
              AddObserver(vss_impl.get(),
                          Field(&MediaStreamAllocationConfig::max_bitrate_bps,
                                Eq(encoder_config.max_bitrate_bps))))
      .InSequence(s);

  vss_impl->Start();
  time_controller_.AdvanceTime(TimeDelta::Zero());

  // Trigger configuration change with stream still having 0 max bitrate.
  std::vector<VideoStream> streams = encoder_config.simulcast_layers;
  streams[0].max_bitrate_bps = 0;

  // Expect that the global max bitrate is still used because the stream
  // doesn't provide a max bitrate.
  EXPECT_CALL(bitrate_allocator_,
              AddObserver(vss_impl.get(),
                          Field(&MediaStreamAllocationConfig::max_bitrate_bps,
                                Eq(encoder_config.max_bitrate_bps))))
      .InSequence(s);

  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          streams, false, VideoEncoderConfig::ContentType::kRealtimeVideo,
          /*min_transmit_bitrate_bps*/ 30000);
  time_controller_.AdvanceTime(TimeDelta::Zero());

  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).InSequence(s);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, MaxBitrateZeroIfNoMaxSetAnywhere) {
  VideoEncoderConfig encoder_config = TestVideoEncoderConfig();
  ASSERT_THAT(encoder_config.simulcast_layers, SizeIs(1));
  encoder_config.max_bitrate_bps = 0;
  encoder_config.simulcast_layers[0].max_bitrate_bps = 0;

  auto vss_impl = CreateVideoSendStreamImpl(encoder_config.Copy());

  Sequence s;
  EXPECT_CALL(
      bitrate_allocator_,
      AddObserver(vss_impl.get(),
                  Field(&MediaStreamAllocationConfig::max_bitrate_bps, Eq(0))))
      .InSequence(s);

  vss_impl->Start();
  time_controller_.AdvanceTime(TimeDelta::Zero());

  std::vector<VideoStream> streams = encoder_config.simulcast_layers;
  streams[0].max_bitrate_bps = 0;

  EXPECT_CALL(
      bitrate_allocator_,
      AddObserver(vss_impl.get(),
                  Field(&MediaStreamAllocationConfig::max_bitrate_bps, Eq(0))))
      .InSequence(s);

  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          streams, false, VideoEncoderConfig::ContentType::kRealtimeVideo,
          /*min_transmit_bitrate_bps*/ 30000);
  time_controller_.AdvanceTime(TimeDelta::Zero());

  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).InSequence(s);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       MaxBitrateFromGlobalConfigIfSpatialLayersMissingBitrate) {
  VideoEncoderConfig encoder_config = TestVideoEncoderConfig();
  encoder_config.max_bitrate_bps = 2500000;

  encoder_config.simulcast_layers.clear();
  SpatialLayer layer;
  layer.active = true;
  layer.maxBitrate = 0;
  encoder_config.spatial_layers.push_back(layer);
  encoder_config.number_of_streams = 1;

  auto vss_impl = CreateVideoSendStreamImpl(encoder_config.Copy());

  Sequence s;
  EXPECT_CALL(bitrate_allocator_,
              AddObserver(vss_impl.get(),
                          Field(&MediaStreamAllocationConfig::max_bitrate_bps,
                                Eq(encoder_config.max_bitrate_bps))))
      .InSequence(s);

  vss_impl->Start();
  time_controller_.AdvanceTime(TimeDelta::Zero());

  std::vector<VideoStream> streams;
  VideoStream stream;
  stream.active = true;
  stream.max_bitrate_bps = 0;
  stream.bitrate_priority = 1.0;
  streams.push_back(stream);

  EXPECT_CALL(bitrate_allocator_,
              AddObserver(vss_impl.get(),
                          Field(&MediaStreamAllocationConfig::max_bitrate_bps,
                                Eq(encoder_config.max_bitrate_bps))))
      .InSequence(s);

  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          streams, false, VideoEncoderConfig::ContentType::kRealtimeVideo,
          /*min_transmit_bitrate_bps*/ 30000);
  time_controller_.AdvanceTime(TimeDelta::Zero());

  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).InSequence(s);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       MaxBitrateUpdatedOnReconfigurationIfSimulcastLayersMissingBitrate) {
  VideoEncoderConfig encoder_config = TestVideoEncoderConfig();
  ASSERT_THAT(encoder_config.simulcast_layers, SizeIs(1));
  encoder_config.max_bitrate_bps = 2500000;
  encoder_config.simulcast_layers[0].max_bitrate_bps = 0;

  auto vss_impl = CreateVideoSendStreamImpl(encoder_config.Copy());

  Sequence s;
  EXPECT_CALL(bitrate_allocator_,
              AddObserver(vss_impl.get(),
                          Field(&MediaStreamAllocationConfig::max_bitrate_bps,
                                Eq(encoder_config.max_bitrate_bps))))
      .InSequence(s);

  vss_impl->Start();
  time_controller_.AdvanceTime(TimeDelta::Zero());

  VideoEncoderConfig new_config = encoder_config.Copy();
  new_config.max_bitrate_bps = 3500000;

  vss_impl->ReconfigureVideoEncoder(new_config.Copy());

  std::vector<VideoStream> streams = new_config.simulcast_layers;
  streams[0].max_bitrate_bps = 0;

  EXPECT_CALL(bitrate_allocator_,
              AddObserver(vss_impl.get(),
                          Field(&MediaStreamAllocationConfig::max_bitrate_bps,
                                Eq(new_config.max_bitrate_bps))))
      .InSequence(s);

  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          streams, false, VideoEncoderConfig::ContentType::kRealtimeVideo,
          /*min_transmit_bitrate_bps*/ 30000);
  time_controller_.AdvanceTime(TimeDelta::Zero());

  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).InSequence(s);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       DoNotRegistersAsBitrateObserverOnStrayEncodedImage) {
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());

  EncodedImage encoded_image;
  CodecSpecificInfo codec_specific;
  ON_CALL(rtp_video_sender_, OnEncodedImage)
      .WillByDefault(Return(
          EncodedImageCallback::Result(EncodedImageCallback::Result::OK)));

  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _))
      .Times(AnyNumber());
  vss_impl->Start();
  time_controller_.AdvanceTime(TimeDelta::Zero());

  // VideoSendStreamImpl gets an allocated bitrate.
  const uint32_t kBitrateBps = 100000;
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(kBitrateBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kBitrateBps));
  // A frame is encoded.
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->ProcessEncodedImage(encoded_image, &codec_specific, kPostTime);

  // Expect allocation to be removed if encoder stop producing frames.
  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).Times(1);
  time_controller_.AdvanceTime(TimeDelta::Seconds(5));
  Mock::VerifyAndClearExpectations(&bitrate_allocator_);

  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _)).Times(0);

  VideoEncoderConfig no_active_encodings = TestVideoEncoderConfig();
  no_active_encodings.simulcast_layers[0].active = false;
  vss_impl->ReconfigureVideoEncoder(std::move(no_active_encodings));

  // Expect that allocation in not resumed if a stray encoded image is received.
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->ProcessEncodedImage(encoded_image, &codec_specific, kPostTime);

  time_controller_.AdvanceTime(TimeDelta::Zero());

  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, SendsEncodedImageOnNetworkThread) {
  EXPECT_CALL(rtp_video_sender_, GetRtpTimestampOffsets())
      .WillOnce(Return(std::vector<uint32_t>{1000}));
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());
  TaskQueueBase* const network_queue = time_controller_.GetMainThread();

  EXPECT_EQ(
      static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
          ->GetRtpTimestampOffsets(),
      std::vector<uint32_t>{1000});

  bool sent = false;
  EXPECT_CALL(rtp_video_sender_, OnEncodedImage)
      .WillOnce([&](const EncodedImage& encoded_image,
                    const CodecSpecificInfo* codec_specific_info) {
        EXPECT_TRUE(network_queue->IsCurrent());
        EXPECT_EQ(encoded_image.RtpTimestamp(), 123u);
        EXPECT_THAT(codec_specific_info,
                    Pointee(Field(&CodecSpecificInfo::codecType,
                                  VideoCodecType::kVideoCodecVP8)));
        sent = true;
        return EncodedImageCallback::Result(
            EncodedImageCallback::Result::ERROR_SEND_FAILED);
      });

  EncodedImage encoded_image;
  encoded_image.SetRtpTimestamp(123);
  encoded_image.SetSimulcastIndex(0);
  CodecSpecificInfo codec_specific;
  codec_specific.codecType = VideoCodecType::kVideoCodecVP8;
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->ProcessEncodedImage(encoded_image, &codec_specific, kPostTime);
  EXPECT_TRUE(sent);
}

TEST_F(VideoSendStreamImplTest, SendsEncodedImageWithoutCodecSpecificInfo) {
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());
  EXPECT_CALL(rtp_video_sender_, OnEncodedImage(_, IsNull()))
      .WillOnce(Return(
          EncodedImageCallback::Result(EncodedImageCallback::Result::OK)));
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->ProcessEncodedImage(EncodedImage(), /*codec_specific_info=*/nullptr,
                            kPostTime);
}

TEST_F(VideoSendStreamImplTest, ReportsEncodedImageToStats) {
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());
  EXPECT_CALL(rtp_video_sender_, OnEncodedImage)
      .WillOnce(Return(
          EncodedImageCallback::Result(EncodedImageCallback::Result::OK)));
  EncodedImage encoded_image;
  encoded_image.qp_ = 17;
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->ProcessEncodedImage(encoded_image, nullptr, kPostTime);
  VideoSendStream::Stats stats = vss_impl->GetStats();
  EXPECT_EQ(stats.frames_encoded, 1u);
  EXPECT_EQ(stats.substreams[config_.rtp.ssrcs[0]].qp_sum, 17u);
}

TEST_F(VideoSendStreamImplTest,
       AppliesVideoLayersAllocationOnNetworkThreadBeforeLaterFrames) {
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());
  TaskQueueBase* const network_queue = time_controller_.GetMainThread();

  Sequence s;
  EXPECT_CALL(rtp_video_sender_,
              OnVideoLayersAllocationUpdated(Field(
                  &VideoLayersAllocation::active_spatial_layers, SizeIs(1))))
      .InSequence(s)
      .WillOnce([&] { EXPECT_TRUE(network_queue->IsCurrent()); });
  EXPECT_CALL(rtp_video_sender_, OnEncodedImage)
      .InSequence(s)
      .WillOnce(Return(
          EncodedImageCallback::Result(EncodedImageCallback::Result::OK)));

  VideoLayersAllocation allocation;
  allocation.active_spatial_layers.push_back({.rtp_stream_index = 0});
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnVideoLayersAllocationUpdated(allocation);
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->ProcessEncodedImage(EncodedImage(), /*codec_specific_info=*/nullptr,
                            kPostTime);
}

TEST_F(VideoSendStreamImplTest, UpdatesObserverOnConfigurationChange) {
  const bool kSuspend = false;
  config_.suspend_below_min_bitrate = kSuspend;
  config_.rtp.extensions.emplace_back(RtpExtension::kTransportSequenceNumberUri,
                                      RtpHeaderExtensionId(1));
  config_.rtp.ssrcs.emplace_back(1);
  config_.rtp.ssrcs.emplace_back(2);

  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());

  vss_impl->Start();

  // QVGA + VGA configuration matching defaults in
  // media/engine/simulcast.cc.
  VideoStream qvga_stream;
  qvga_stream.width = 320;
  qvga_stream.height = 180;
  qvga_stream.max_framerate = 30;
  qvga_stream.min_bitrate_bps = 30000;
  qvga_stream.target_bitrate_bps = 150000;
  qvga_stream.max_bitrate_bps = 200000;
  qvga_stream.max_qp = 56;
  qvga_stream.bitrate_priority = 1;

  VideoStream vga_stream;
  vga_stream.width = 640;
  vga_stream.height = 360;
  vga_stream.max_framerate = 30;
  vga_stream.min_bitrate_bps = 150000;
  vga_stream.target_bitrate_bps = 500000;
  vga_stream.max_bitrate_bps = 700000;
  vga_stream.max_qp = 56;
  vga_stream.bitrate_priority = 1;

  int min_transmit_bitrate_bps = 30000;

  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _))
      .WillRepeatedly(
          [&](BitrateAllocatorObserver*, MediaStreamAllocationConfig config) {
            EXPECT_EQ(config.min_bitrate_bps,
                      static_cast<uint32_t>(min_transmit_bitrate_bps));
            EXPECT_EQ(config.max_bitrate_bps,
                      static_cast<uint32_t>(qvga_stream.max_bitrate_bps +
                                            vga_stream.max_bitrate_bps));
            if (config.pad_up_bitrate_bps != 0) {
              EXPECT_EQ(config.pad_up_bitrate_bps,
                        static_cast<uint32_t>(qvga_stream.target_bitrate_bps +
                                              vga_stream.min_bitrate_bps));
            }
            EXPECT_EQ(config.enforce_min_bitrate, !kSuspend);
          });

  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          std::vector<VideoStream>{qvga_stream, vga_stream}, false,
          VideoEncoderConfig::ContentType::kRealtimeVideo,
          min_transmit_bitrate_bps);
  time_controller_.AdvanceTime(TimeDelta::Zero());
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, UpdatesObserverOnConfigurationChangeWithAlr) {
  const bool kSuspend = false;
  config_.suspend_below_min_bitrate = kSuspend;
  config_.rtp.extensions.emplace_back(RtpExtension::kTransportSequenceNumberUri,
                                      RtpHeaderExtensionId(1));
  config_.periodic_alr_bandwidth_probing = true;
  config_.rtp.ssrcs.emplace_back(1);
  config_.rtp.ssrcs.emplace_back(2);

  auto vss_impl = CreateVideoSendStreamImpl(
      TestVideoEncoderConfig(VideoEncoderConfig::ContentType::kScreen));
  vss_impl->Start();

  // Simulcast screenshare.
  VideoStream low_stream;
  low_stream.width = 1920;
  low_stream.height = 1080;
  low_stream.max_framerate = 5;
  low_stream.min_bitrate_bps = 30000;
  low_stream.target_bitrate_bps = 200000;
  low_stream.max_bitrate_bps = 1000000;
  low_stream.num_temporal_layers = 2;
  low_stream.max_qp = 56;
  low_stream.bitrate_priority = 1;

  VideoStream high_stream;
  high_stream.width = 1920;
  high_stream.height = 1080;
  high_stream.max_framerate = 30;
  high_stream.min_bitrate_bps = 60000;
  high_stream.target_bitrate_bps = 1250000;
  high_stream.max_bitrate_bps = 1250000;
  high_stream.num_temporal_layers = 2;
  high_stream.max_qp = 56;
  high_stream.bitrate_priority = 1;

  // With ALR probing, this will be the padding target instead of
  // low_stream.target_bitrate_bps + high_stream.min_bitrate_bps.
  int min_transmit_bitrate_bps = 400000;

  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _))
      .WillRepeatedly(
          [&](BitrateAllocatorObserver*, MediaStreamAllocationConfig config) {
            EXPECT_EQ(config.min_bitrate_bps,
                      static_cast<uint32_t>(low_stream.min_bitrate_bps));
            EXPECT_EQ(config.max_bitrate_bps,
                      static_cast<uint32_t>(low_stream.max_bitrate_bps +
                                            high_stream.max_bitrate_bps));
            if (config.pad_up_bitrate_bps != 0) {
              EXPECT_EQ(config.pad_up_bitrate_bps,
                        static_cast<uint32_t>(min_transmit_bitrate_bps));
            }
            EXPECT_EQ(config.enforce_min_bitrate, !kSuspend);
          });
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          std::vector<VideoStream>{low_stream, high_stream}, false,
          VideoEncoderConfig::ContentType::kScreen, min_transmit_bitrate_bps);
  time_controller_.AdvanceTime(TimeDelta::Zero());
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       UpdatesObserverOnConfigurationChangeWithSimulcastVideoHysteresis) {
  auto field_trials =
      SetFieldTrial("WebRTC-VideoRateControl", "video_hysteresis:1.25");
  config_.rtp.ssrcs.emplace_back(1);
  config_.rtp.ssrcs.emplace_back(2);

  auto vss_impl =
      CreateVideoSendStreamImpl(TestVideoEncoderConfig(), &field_trials);

  vss_impl->Start();
  // 2-layer video simulcast.
  VideoStream low_stream;
  low_stream.width = 320;
  low_stream.height = 240;
  low_stream.max_framerate = 30;
  low_stream.min_bitrate_bps = 30000;
  low_stream.target_bitrate_bps = 100000;
  low_stream.max_bitrate_bps = 200000;
  low_stream.max_qp = 56;
  low_stream.bitrate_priority = 1;

  VideoStream high_stream;
  high_stream.width = 640;
  high_stream.height = 480;
  high_stream.max_framerate = 30;
  high_stream.min_bitrate_bps = 150000;
  high_stream.target_bitrate_bps = 500000;
  high_stream.max_bitrate_bps = 750000;
  high_stream.max_qp = 56;
  high_stream.bitrate_priority = 1;

  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _))
      .WillRepeatedly([&](BitrateAllocatorObserver*,
                          MediaStreamAllocationConfig config) {
        EXPECT_EQ(config.min_bitrate_bps,
                  static_cast<uint32_t>(low_stream.min_bitrate_bps));
        EXPECT_EQ(config.max_bitrate_bps,
                  static_cast<uint32_t>(low_stream.max_bitrate_bps +
                                        high_stream.max_bitrate_bps));
        if (config.pad_up_bitrate_bps != 0) {
          EXPECT_EQ(config.pad_up_bitrate_bps,
                    static_cast<uint32_t>(low_stream.target_bitrate_bps +
                                          1.25 * high_stream.min_bitrate_bps));
        }
      });

  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          std::vector<VideoStream>{low_stream, high_stream}, false,
          VideoEncoderConfig::ContentType::kRealtimeVideo,
          /*min_transmit_bitrate_bps=*/
          0);
  time_controller_.AdvanceTime(TimeDelta::Zero());
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       EnablesAlrProbingAndSetsQueueTimeLimitForScreenshare) {
  EXPECT_CALL(transport_controller_, EnablePeriodicAlrProbing(true));
  EXPECT_CALL(transport_controller_, SetQueueTimeLimit(2875));

  auto vss_impl = CreateVideoSendStreamImpl(
      TestVideoEncoderConfig(VideoEncoderConfig::ContentType::kScreen));
  vss_impl->Start();
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       SetsScreenshareQueueTimeLimitFromAlrExperiment) {
  auto field_trials =
      SetFieldTrial(AlrExperimentSettings::kScreenshareProbingBweExperimentName,
                    "1.0,1234,80,40,-60,3");
  EXPECT_CALL(transport_controller_, EnablePeriodicAlrProbing(true));
  EXPECT_CALL(transport_controller_, SetQueueTimeLimit(1234));

  auto vss_impl = CreateVideoSendStreamImpl(
      TestVideoEncoderConfig(VideoEncoderConfig::ContentType::kScreen),
      &field_trials);
  vss_impl->Start();
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       DisablesAlrProbingAndSetsDefaultQueueTimeLimitForRealtimeVideo) {
  EXPECT_CALL(transport_controller_, EnablePeriodicAlrProbing(false));
  EXPECT_CALL(
      transport_controller_,
      SetQueueTimeLimit(PacingController::kMaxExpectedQueueLength.ms()));

  auto vss_impl = CreateVideoSendStreamImpl(
      TestVideoEncoderConfig(VideoEncoderConfig::ContentType::kRealtimeVideo));
  vss_impl->Start();
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, SetsQueueTimeLimitFromVideoPacingFieldTrial) {
  auto field_trials = SetFieldTrial("WebRTC-Video-Pacing", "max_delay:500ms");
  EXPECT_CALL(transport_controller_, EnablePeriodicAlrProbing(false));
  EXPECT_CALL(transport_controller_, SetQueueTimeLimit(500));

  auto vss_impl = CreateVideoSendStreamImpl(
      TestVideoEncoderConfig(VideoEncoderConfig::ContentType::kRealtimeVideo),
      &field_trials);
  vss_impl->Start();
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, PriorityBitrateConfigInactiveByDefault) {
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());
  EXPECT_CALL(
      bitrate_allocator_,
      AddObserver(
          vss_impl.get(),
          Field(&MediaStreamAllocationConfig::priority_bitrate_bps, 0)));
  vss_impl->Start();
  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).Times(1);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, CallsVideoStreamEncoderOnBitrateUpdate) {
  const bool kSuspend = false;
  config_.suspend_below_min_bitrate = kSuspend;
  config_.rtp.extensions.emplace_back(RtpExtension::kTransportSequenceNumberUri,
                                      RtpHeaderExtensionId(1));
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());

  vss_impl->Start();
  VideoStream qvga_stream;
  qvga_stream.width = 320;
  qvga_stream.height = 180;
  qvga_stream.max_framerate = 30;
  qvga_stream.min_bitrate_bps = 30000;
  qvga_stream.target_bitrate_bps = 150000;
  qvga_stream.max_bitrate_bps = 200000;
  qvga_stream.max_qp = 56;
  qvga_stream.bitrate_priority = 1;

  int min_transmit_bitrate_bps = 30000;

  config_.rtp.ssrcs.emplace_back(1);

  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          std::vector<VideoStream>{qvga_stream}, false,
          VideoEncoderConfig::ContentType::kRealtimeVideo,
          min_transmit_bitrate_bps);
  time_controller_.AdvanceTime(TimeDelta::Zero());

  const DataRate network_constrained_rate =
      DataRate::BitsPerSec(qvga_stream.target_bitrate_bps);
  BitrateAllocationUpdate update;
  update.target_bitrate = network_constrained_rate;
  update.round_trip_time = TimeDelta::Millis(1);
  EXPECT_CALL(rtp_video_sender_, OnBitrateUpdated(update, _));
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(network_constrained_rate.bps()));
  EXPECT_CALL(*video_stream_encoder_,
              OnBitrateUpdated(network_constrained_rate,
                               network_constrained_rate, 0, _, 0));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(update);

  // Test allocation where the link allocation is larger than the
  // target, meaning we have some headroom on the link.
  const DataRate qvga_max_bitrate =
      DataRate::BitsPerSec(qvga_stream.max_bitrate_bps);
  const DataRate headroom = DataRate::BitsPerSec(50000);
  const DataRate rate_with_headroom = qvga_max_bitrate + headroom;
  update.target_bitrate = rate_with_headroom;
  EXPECT_CALL(rtp_video_sender_, OnBitrateUpdated(update, _));
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(rate_with_headroom.bps()));
  EXPECT_CALL(*video_stream_encoder_,
              OnBitrateUpdated(qvga_max_bitrate, rate_with_headroom, 0, _, 0));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(update);

  // Add protection bitrate to the mix, this should be subtracted
  // from the headroom.
  const uint32_t protection_bitrate_bps = 10000;
  EXPECT_CALL(rtp_video_sender_, GetProtectionBitrateBps())
      .WillOnce(Return(protection_bitrate_bps));

  EXPECT_CALL(rtp_video_sender_, OnBitrateUpdated(update, _));
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(rate_with_headroom.bps()));
  const DataRate headroom_minus_protection =
      rate_with_headroom - DataRate::BitsPerSec(protection_bitrate_bps);
  EXPECT_CALL(
      *video_stream_encoder_,
      OnBitrateUpdated(qvga_max_bitrate, headroom_minus_protection, 0, _, 0));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(update);

  // Protection bitrate exceeds head room, link allocation should be
  // capped to target bitrate.
  EXPECT_CALL(rtp_video_sender_, GetProtectionBitrateBps())
      .WillOnce(Return(headroom.bps() + 1000));
  EXPECT_CALL(rtp_video_sender_, OnBitrateUpdated(update, _));
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(rate_with_headroom.bps()));
  EXPECT_CALL(*video_stream_encoder_,
              OnBitrateUpdated(qvga_max_bitrate, qvga_max_bitrate, 0, _, 0));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(update);

  // Set rates to zero on stop.
  EXPECT_CALL(*video_stream_encoder_,
              OnBitrateUpdated(DataRate::Zero(), DataRate::Zero(), 0, 0, 0));
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, ForwardsCsrcsToRtpVideoSender) {
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());
  std::vector<uint32_t> csrcs = {1, 2, 3};
  EXPECT_CALL(rtp_video_sender_, SetCsrcs(ElementsAreArray(csrcs)));
  vss_impl->SetCsrcs(csrcs);
}

TEST_F(VideoSendStreamImplTest, DisablesPaddingOnPausedEncoder) {
  int padding_bitrate = 0;
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());

  // Capture padding bitrate for testing.
  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _))
      .WillRepeatedly(
          [&](BitrateAllocatorObserver*, MediaStreamAllocationConfig config) {
            padding_bitrate = config.pad_up_bitrate_bps;
          });
  // If observer is removed, no padding will be sent.
  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get()))
      .WillRepeatedly([&](BitrateAllocatorObserver*) { padding_bitrate = 0; });

  EXPECT_CALL(rtp_video_sender_, OnEncodedImage)
      .WillRepeatedly(Return(
          EncodedImageCallback::Result(EncodedImageCallback::Result::OK)));
  const bool kSuspend = false;
  config_.suspend_below_min_bitrate = kSuspend;
  config_.rtp.extensions.emplace_back(RtpExtension::kTransportSequenceNumberUri,
                                      RtpHeaderExtensionId(1));
  VideoStream qvga_stream;
  qvga_stream.width = 320;
  qvga_stream.height = 180;
  qvga_stream.max_framerate = 30;
  qvga_stream.min_bitrate_bps = 30000;
  qvga_stream.target_bitrate_bps = 150000;
  qvga_stream.max_bitrate_bps = 200000;
  qvga_stream.max_qp = 56;
  qvga_stream.bitrate_priority = 1;

  int min_transmit_bitrate_bps = 30000;

  config_.rtp.ssrcs.emplace_back(1);
  vss_impl->Start();
  // Starts without padding.
  EXPECT_EQ(0, padding_bitrate);
  // Reconfigure e.g. due to a fake frame.
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->OnEncoderConfigurationChanged(
          std::vector<VideoStream>{qvga_stream}, false,
          VideoEncoderConfig::ContentType::kRealtimeVideo,
          min_transmit_bitrate_bps);
  time_controller_.AdvanceTime(TimeDelta::Zero());
  // Still no padding because no actual frames were passed, only
  // reconfiguration happened.
  EXPECT_EQ(0, padding_bitrate);

  // Unpause encoder.
  const uint32_t kBitrateBps = 100000;
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(kBitrateBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kBitrateBps));

  // A frame is encoded.
  EncodedImage encoded_image;
  CodecSpecificInfo codec_specific;
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->ProcessEncodedImage(encoded_image, &codec_specific, kPostTime);
  time_controller_.AdvanceTime(TimeDelta::Zero());
  // Only after actual frame is encoded are we enabling the padding.
  EXPECT_GT(padding_bitrate, 0);

  time_controller_.AdvanceTime(TimeDelta::Seconds(5));
  // Since no more frames are sent the last 5s, no padding is supposed to be
  // sent.
  EXPECT_EQ(0, padding_bitrate);
  testing::Mock::VerifyAndClearExpectations(&bitrate_allocator_);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, KeepAliveOnFrameDropped) {
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());
  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).Times(0);
  vss_impl->Start();
  const uint32_t kBitrateBps = 100000;
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(kBitrateBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kBitrateBps));
  // Keep the stream from deallocating by dropping a frame.
  static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
      ->ProcessFrameDropped();
  time_controller_.AdvanceTime(TimeDelta::Seconds(2));
  testing::Mock::VerifyAndClearExpectations(&bitrate_allocator_);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, ConfiguresBitratesForSvc) {
  struct TestConfig {
    bool screenshare = false;
    bool alr = false;
    int min_padding_bitrate_bps = 0;
  };

  std::vector<TestConfig> test_variants;
  for (bool screenshare : {false, true}) {
    for (bool alr : {false, true}) {
      for (int min_padding : {0, 400000}) {
        test_variants.push_back({.screenshare = screenshare,
                                 .alr = alr,
                                 .min_padding_bitrate_bps = min_padding});
      }
    }
  }

  for (const TestConfig& test_config : test_variants) {
    const bool kSuspend = false;
    config_.suspend_below_min_bitrate = kSuspend;
    config_.rtp.extensions.emplace_back(
        RtpExtension::kTransportSequenceNumberUri, RtpHeaderExtensionId(1));
    config_.periodic_alr_bandwidth_probing = test_config.alr;
    auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(
        test_config.screenshare
            ? VideoEncoderConfig::ContentType::kScreen
            : VideoEncoderConfig::ContentType::kRealtimeVideo));

    vss_impl->Start();

    // Svc
    VideoStream stream;
    stream.width = 1920;
    stream.height = 1080;
    stream.max_framerate = 30;
    stream.min_bitrate_bps = 60000;
    stream.target_bitrate_bps = 6000000;
    stream.max_bitrate_bps = 1250000;
    stream.num_temporal_layers = 2;
    stream.max_qp = 56;
    stream.bitrate_priority = 1;

    config_.rtp.ssrcs.emplace_back(1);
    config_.rtp.ssrcs.emplace_back(2);

    EXPECT_CALL(
        bitrate_allocator_,
        AddObserver(
            vss_impl.get(),
            AllOf(Field(&MediaStreamAllocationConfig::min_bitrate_bps,
                        static_cast<uint32_t>(stream.min_bitrate_bps)),
                  Field(&MediaStreamAllocationConfig::max_bitrate_bps,
                        static_cast<uint32_t>(stream.max_bitrate_bps)),
                  // Stream not yet active - no padding.
                  Field(&MediaStreamAllocationConfig::pad_up_bitrate_bps, 0u),
                  Field(&MediaStreamAllocationConfig::enforce_min_bitrate,
                        !kSuspend))));
    static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
        ->OnEncoderConfigurationChanged(
            std::vector<VideoStream>{stream}, true,
            test_config.screenshare
                ? VideoEncoderConfig::ContentType::kScreen
                : VideoEncoderConfig::ContentType::kRealtimeVideo,
            test_config.min_padding_bitrate_bps);
    time_controller_.AdvanceTime(TimeDelta::Zero());
    ::testing::Mock::VerifyAndClearExpectations(&bitrate_allocator_);

    // Simulate an encoded image, this will turn the stream active and
    // enable padding.
    EXPECT_CALL(rtp_video_sender_, OnEncodedImage)
        .WillRepeatedly(Return(
            EncodedImageCallback::Result(EncodedImageCallback::Result::OK)));
    // Screensharing implicitly forces ALR.
    const bool using_alr = test_config.alr || test_config.screenshare;
    // If ALR is used, pads only to min bitrate as rampup is handled by
    // probing. Otherwise target_bitrate contains the padding target.
    int expected_padding =
        using_alr ? stream.min_bitrate_bps
                  : static_cast<int>(stream.target_bitrate_bps *
                                     (test_config.screenshare ? 1.35 : 1.2));
    // Min padding bitrate may override padding target.
    expected_padding =
        std::max(expected_padding, test_config.min_padding_bitrate_bps);
    EXPECT_CALL(
        bitrate_allocator_,
        AddObserver(
            vss_impl.get(),
            AllOf(Field(&MediaStreamAllocationConfig::min_bitrate_bps,
                        static_cast<uint32_t>(stream.min_bitrate_bps)),
                  Field(&MediaStreamAllocationConfig::max_bitrate_bps,
                        static_cast<uint32_t>(stream.max_bitrate_bps)),
                  // Stream now active - min bitrate use as padding target
                  // when ALR is active.
                  Field(&MediaStreamAllocationConfig::pad_up_bitrate_bps,
                        expected_padding),
                  Field(&MediaStreamAllocationConfig::enforce_min_bitrate,
                        !kSuspend))));
    EncodedImage encoded_image;
    CodecSpecificInfo codec_specific;

    static_cast<VideoStreamEncoderInterface::EncoderSink*>(vss_impl.get())
        ->ProcessEncodedImage(encoded_image, &codec_specific, kPostTime);
    time_controller_.AdvanceTime(TimeDelta::Zero());
    Mock::VerifyAndClearExpectations(&bitrate_allocator_);

    vss_impl->Stop();
  }
}

TEST_F(VideoSendStreamImplTest, TestElasticityForRealtimeVideo) {
  auto vss_impl = CreateVideoSendStreamImpl(
      TestVideoEncoderConfig(VideoEncoderConfig::ContentType::kRealtimeVideo));
  EXPECT_CALL(bitrate_allocator_,
              AddObserver(vss_impl.get(),
                          Field(&MediaStreamAllocationConfig::rate_elasticity,
                                TrackRateElasticity::kCanConsumeExtraRate)));
  vss_impl->Start();
  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get()));
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, TestElasticityForScreenshare) {
  auto vss_impl = CreateVideoSendStreamImpl(
      TestVideoEncoderConfig(VideoEncoderConfig::ContentType::kScreen));
  EXPECT_CALL(bitrate_allocator_,
              AddObserver(vss_impl.get(),
                          Field(&MediaStreamAllocationConfig::rate_elasticity,
                                std::nullopt)));
  vss_impl->Start();
  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get()));
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, GenerateKeyFrameWithMismatchedRids) {
  // Multiple RIDs available for simulcast.
  config_.rtp.rids = {"a", "b", "c"};
  // Single encoder config (no simulcast, or potentially SVC).
  auto vss_impl = CreateVideoSendStreamImpl(
      TestVideoEncoderConfig(VideoEncoderConfig::ContentType::kRealtimeVideo));
  vss_impl->Start();
  // Generating a keyframe on a RID that is not available should be a noop.
  vss_impl->GenerateKeyFrame({"c"});
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, GeneratesKeyframePerStreamWhenFeatureEnabled) {
  FieldTrials field_trials =
      CreateTestFieldTrials("WebRTC-Video-PerSsrcKeyframes/Enabled/");

  // Set up 2 SSRC/layers.
  config_.rtp.ssrcs.clear();
  config_.rtp.ssrcs.push_back(1111);
  config_.rtp.ssrcs.push_back(2222);

  RtpSenderObservers observers;
  EXPECT_CALL(transport_controller_, CreateRtpVideoSender)
      .WillOnce(WithArg<5>([&](const RtpSenderObservers& obs) {
        observers = obs;
        return &rtp_video_sender_;
      }));

  VideoEncoderConfig encoder_config = TestVideoEncoderConfig();
  encoder_config.simulcast_layers.push_back(VideoStream());  // total 2 layers
  auto video_send_stream =
      CreateVideoSendStreamImpl(std::move(encoder_config), &field_trials);

  ASSERT_NE(observers.intra_frame_callback, nullptr);

  // Trigger intra frame request on the first SSRC.
  std::vector<VideoFrameType> expected_layers = {
      VideoFrameType::kVideoFrameKey, VideoFrameType::kVideoFrameDelta};
  EXPECT_CALL(*video_stream_encoder_, SendKeyFrame(expected_layers)).Times(1);

  observers.intra_frame_callback->OnReceivedIntraFrameRequest(1111);
}

TEST_F(VideoSendStreamImplTest,
       GeneratesKeyframesOnAllStreamsWhenFeatureDisabled) {
  FieldTrials field_trials =
      CreateTestFieldTrials("WebRTC-Video-PerSsrcKeyframes/Disabled/");

  // Set up 2 SSRC/layers.
  config_.rtp.ssrcs.clear();
  config_.rtp.ssrcs.push_back(1111);
  config_.rtp.ssrcs.push_back(2222);

  RtpSenderObservers observers;
  EXPECT_CALL(transport_controller_, CreateRtpVideoSender)
      .WillOnce(WithArg<5>([&](const RtpSenderObservers& obs) {
        observers = obs;
        return &rtp_video_sender_;
      }));

  VideoEncoderConfig encoder_config = TestVideoEncoderConfig();
  encoder_config.simulcast_layers.push_back(VideoStream());  // total 2 layers
  auto video_send_stream =
      CreateVideoSendStreamImpl(std::move(encoder_config), &field_trials);

  ASSERT_NE(observers.intra_frame_callback, nullptr);

  // Trigger intra frame request on the first SSRC.
  EXPECT_CALL(*video_stream_encoder_, SendKeyFrame(::testing::IsEmpty()))
      .Times(1);

  observers.intra_frame_callback->OnReceivedIntraFrameRequest(1111);
}

TEST_F(VideoSendStreamImplTest, DefersSetSourceUntilRetiringEncodersDrained) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());
  test::FrameForwarder source;
  MockFunction<void()> checkpoint;
  {
    InSequence seq;
    EXPECT_CALL(checkpoint, Call());
    EXPECT_CALL(*video_stream_encoder_,
                SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE));
  }

  vss_impl->SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
  checkpoint.Call();

  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
}

TEST_F(VideoSendStreamImplTest,
       RequestsRefreshFrameWhenAttachingDeferredSource) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());
  MockFrameForwarder source;
  MockFunction<void()> checkpoint;
  {
    InSequence seq;
    EXPECT_CALL(checkpoint, Call());
    EXPECT_CALL(*video_stream_encoder_,
                SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE));
    EXPECT_CALL(source, RequestRefreshFrame());
  }

  vss_impl->SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
  checkpoint.Call();

  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
}

TEST_F(VideoSendStreamImplTest,
       DoesNotTimeOutEncoderActivityWhileRetiringEncodersDrain) {
  RetiredQueueTracker tracker;
  tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());

  vss_impl->Start();
  constexpr uint32_t kBitrateBps = 300000;
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(kBitrateBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kBitrateBps));

  MockFunction<void()> checkpoint;
  {
    InSequence seq;
    EXPECT_CALL(checkpoint, Call());
    EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get()));
  }

  // Advancing well past kEncoderTimeOut while retiring encoders are still
  // draining must not trigger SignalEncoderTimedOut().
  time_controller_.AdvanceTime(2 * VideoSendStreamImpl::kEncoderTimeOut +
                               TimeDelta::Seconds(1));
  checkpoint.Call();

  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, RestartsEncoderActivityTimeoutOnDrain) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());

  vss_impl->Start();
  constexpr uint32_t kBitrateBps = 300000;
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(kBitrateBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kBitrateBps));

  MockFunction<void()> before_timeout;
  MockFunction<void()> after_timeout;
  {
    InSequence seq;
    EXPECT_CALL(before_timeout, Call());
    EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get()));
    EXPECT_CALL(after_timeout, Call());
    EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get()));
  }

  // Drain midway through a kEncoderTimeOut period so a non-restarted timer
  // would expire early.
  time_controller_.AdvanceTime(VideoSendStreamImpl::kEncoderTimeOut / 2);
  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());

  constexpr TimeDelta kMargin = TimeDelta::Millis(100);
  time_controller_.AdvanceTime(VideoSendStreamImpl::kEncoderTimeOut - kMargin);
  before_timeout.Call();

  // After a full kEncoderTimeOut post-drain with no encoded frames, the
  // activity timer triggers SignalEncoderTimedOut().
  time_controller_.AdvanceTime(2 * kMargin);
  after_timeout.Call();

  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, StopPermanentlyReturnsEncoderQueueFromStop) {
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig());

  auto encoder_queue = env_.task_queue_factory().CreateTaskQueue(
      "AsyncStopTestQueue", TaskQueueFactory::Priority::kNormal);
  TaskQueueBase* expected_queue = encoder_queue.get();
  EXPECT_CALL(*video_stream_encoder_, Stop())
      .WillOnce(Return(ByMove(std::move(encoder_queue))));

  VideoSendStreamImpl::RtpStateMap rtp_states;
  VideoSendStreamImpl::RtpPayloadStateMap payload_states;
  std::unique_ptr<TaskQueueBase, TaskQueueDeleter> returned_queue =
      vss_impl->StopPermanentlyAndGetRtpStates(&rtp_states, &payload_states);
  EXPECT_EQ(returned_queue.get(), expected_queue);
}

TEST_F(VideoSendStreamImplTest,
       DefersOnlyLatestBitrateUpdateUntilRetiringEncodersDrained) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());
  constexpr uint32_t kInitialBps = 100000;
  constexpr uint32_t kUpdatedBps = 200000;
  MockFunction<void()> checkpoint;
  {
    InSequence seq;
    EXPECT_CALL(checkpoint, Call());
    EXPECT_CALL(*video_stream_encoder_,
                OnBitrateUpdated(DataRate::BitsPerSec(kUpdatedBps),
                                 DataRate::BitsPerSec(kUpdatedBps), _, _, _));
  }

  vss_impl->Start();
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(kInitialBps))
      .WillOnce(Return(kUpdatedBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kInitialBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kUpdatedBps));
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
  checkpoint.Call();

  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());

  // Stop() forwards a zero bitrate update, which gMock treats as unexpected
  // once OnBitrateUpdated has an expectation.
  EXPECT_CALL(*video_stream_encoder_, OnBitrateUpdated);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       StopDuringDeferralOverwritesPendingBitrateUpdateWithZero) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());
  MockFunction<void()> checkpoint;
  {
    InSequence seq;
    EXPECT_CALL(checkpoint, Call());
    EXPECT_CALL(*video_stream_encoder_,
                OnBitrateUpdated(DataRate::Zero(), DataRate::Zero(), 0, 0, 0));
  }

  vss_impl->Start();
  constexpr uint32_t kBitrateBps = 300000;
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(kBitrateBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kBitrateBps));
  vss_impl->Stop();
  checkpoint.Call();

  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
}

TEST_F(VideoSendStreamImplTest,
       DefersOnlyLatestSetSourceUntilRetiringEncodersDrained) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());
  MockFrameForwarder source1;
  MockFrameForwarder source2;
  MockFunction<void()> checkpoint;
  {
    InSequence seq;
    EXPECT_CALL(checkpoint, Call());
    EXPECT_CALL(
        *video_stream_encoder_,
        SetSource(&source2, DegradationPreference::MAINTAIN_RESOLUTION));
    EXPECT_CALL(source2, RequestRefreshFrame());
  }
  EXPECT_CALL(*video_stream_encoder_, SetSource(&source1, _)).Times(0);
  EXPECT_CALL(source1, RequestRefreshFrame()).Times(0);

  vss_impl->SetSource(&source1, DegradationPreference::MAINTAIN_FRAMERATE);
  vss_impl->SetSource(&source2, DegradationPreference::MAINTAIN_RESOLUTION);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
  checkpoint.Call();

  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
}

TEST_F(VideoSendStreamImplTest,
       DeferredSetSourceToNullDoesNotRequestRefreshFrame) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());
  MockFrameForwarder source;
  MockFunction<void()> checkpoint;
  {
    InSequence seq;
    EXPECT_CALL(checkpoint, Call());
    EXPECT_CALL(*video_stream_encoder_,
                SetSource(nullptr, DegradationPreference::BALANCED));
  }
  EXPECT_CALL(*video_stream_encoder_, SetSource(&source, _)).Times(0);
  EXPECT_CALL(source, RequestRefreshFrame()).Times(0);

  vss_impl->SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE);
  vss_impl->SetSource(nullptr, DegradationPreference::BALANCED);
  checkpoint.Call();

  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
}

TEST_F(VideoSendStreamImplTest,
       AppliesDeferredBitrateUpdateBeforeDeferredSetSourceOnDrain) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());
  MockFrameForwarder source;
  constexpr uint32_t kBitrateBps = 250000;
  MockFunction<void()> checkpoint;
  {
    InSequence seq;
    EXPECT_CALL(checkpoint, Call());
    EXPECT_CALL(*video_stream_encoder_,
                OnBitrateUpdated(DataRate::BitsPerSec(kBitrateBps),
                                 DataRate::BitsPerSec(kBitrateBps), _, _, _));
    EXPECT_CALL(*video_stream_encoder_,
                SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE));
    EXPECT_CALL(source, RequestRefreshFrame());
  }

  vss_impl->Start();
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(kBitrateBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kBitrateBps));
  vss_impl->SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE);
  checkpoint.Call();

  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());

  EXPECT_CALL(*video_stream_encoder_, OnBitrateUpdated);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       ReconfigureVideoEncoderForwardsImmediatelyWhileDeferred) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());

  vss_impl->Start();
  VideoEncoderConfig inactive_config = TestVideoEncoderConfig();
  inactive_config.simulcast_layers[0].active = false;
  EXPECT_CALL(*video_stream_encoder_, MockedConfigureEncoder(_, _)).Times(1);
  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).Times(1);
  vss_impl->ReconfigureVideoEncoder(std::move(inactive_config), nullptr);

  // Re-activating encodings while still deferred re-registers with
  // BitrateAllocator, and subsequent bitrate updates stay deferred until drain.
  VideoEncoderConfig active_config = TestVideoEncoderConfig();
  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _)).Times(1);
  EXPECT_CALL(*video_stream_encoder_, MockedConfigureEncoder(_, _)).Times(1);
  vss_impl->ReconfigureVideoEncoder(std::move(active_config), nullptr);

  constexpr uint32_t kBitrateBps = 300000;
  MockFunction<void()> checkpoint;
  {
    InSequence seq;
    EXPECT_CALL(checkpoint, Call());
    EXPECT_CALL(*video_stream_encoder_,
                OnBitrateUpdated(DataRate::BitsPerSec(kBitrateBps),
                                 DataRate::BitsPerSec(kBitrateBps), _, _, _));
    EXPECT_CALL(*video_stream_encoder_, OnBitrateUpdated);
  }
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(kBitrateBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kBitrateBps));
  checkpoint.Call();

  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());

  EXPECT_CALL(bitrate_allocator_, RemoveObserver(vss_impl.get())).Times(1);
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest,
       StopPermanentlyWhileDeferredDoesNotFlushDeferredState) {
  RetiredQueueTracker tracker;
  tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());
  MockFrameForwarder source;
  // StopPermanentlyAndGetRtpStates() must not synchronously flush deferred
  // state into the stopped encoder: neither the deferred source, the deferred
  // 200 kbps update nor the zero update from StopVideoSendStream() may reach
  // it. (No drain is delivered afterwards; in production Call removes the
  // stream from its drain fan-out before stopping it permanently.)
  EXPECT_CALL(*video_stream_encoder_, SetSource(_, _)).Times(0);
  EXPECT_CALL(source, RequestRefreshFrame()).Times(0);
  EXPECT_CALL(*video_stream_encoder_, OnBitrateUpdated).Times(0);

  vss_impl->SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE);
  vss_impl->Start();
  constexpr uint32_t kBitrateBps = 200000;
  EXPECT_CALL(rtp_video_sender_, GetPayloadBitrateBps())
      .WillOnce(Return(kBitrateBps));
  static_cast<BitrateAllocatorObserver*>(vss_impl.get())
      ->OnBitrateUpdated(CreateAllocation(kBitrateBps));

  VideoSendStreamImpl::RtpStateMap rtp_states;
  VideoSendStreamImpl::RtpPayloadStateMap payload_states;
  static_cast<void>(
      vss_impl->StopPermanentlyAndGetRtpStates(&rtp_states, &payload_states));
}

TEST_F(VideoSendStreamImplTest,
       OnEncoderQueuesDrainedWhileNotRunningAttachesSourceWithoutStarting) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());
  MockFrameForwarder source;
  EXPECT_CALL(*video_stream_encoder_,
              SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE))
      .Times(1);
  EXPECT_CALL(source, RequestRefreshFrame()).Times(1);

  vss_impl->SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE);
  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());

  // IsRunning() must still be false: if drain had wrongly started the activity
  // task, Start() would skip StartupVideoSendStream() and never add the
  // observer.
  EXPECT_CALL(bitrate_allocator_, AddObserver(vss_impl.get(), _)).Times(1);
  vss_impl->Start();
  vss_impl->Stop();
}

TEST_F(VideoSendStreamImplTest, RedundantOnEncoderQueuesDrainedIsNoOp) {
  RetiredQueueTracker tracker;
  const RetiredQueueTracker::QueueId id = tracker.BeginDraining();
  auto vss_impl = CreateVideoSendStreamImpl(TestVideoEncoderConfig(),
                                            /*field_trials=*/nullptr,
                                            tracker.CurrentlyRetiring());
  MockFrameForwarder source;
  EXPECT_CALL(*video_stream_encoder_,
              SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE))
      .Times(1);
  EXPECT_CALL(source, RequestRefreshFrame()).Times(1);

  vss_impl->SetSource(&source, DegradationPreference::MAINTAIN_FRAMERATE);
  tracker.EndDraining(id);
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
  vss_impl->OnEncoderQueuesDrained(tracker.DrainedSoFar());
}

}  // namespace internal
}  // namespace webrtc
