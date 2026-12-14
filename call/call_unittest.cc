/*
 *  Copyright (c) 2015 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "call/call.h"

#include <atomic>
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "api/adaptation/resource.h"
#include "api/audio_codecs/audio_decoder_factory.h"
#include "api/environment/environment.h"
#include "api/make_ref_counted.h"
#include "api/media_types.h"
#include "api/rtc_event_log/rtc_event.h"
#include "api/rtp_headers.h"
#include "api/rtp_parameters.h"
#include "api/scoped_refptr.h"
#include "api/task_queue/task_queue_base.h"
#include "api/task_queue/task_queue_factory.h"
#include "api/test/mock_audio_mixer.h"
#include "api/test/mock_video_decoder_factory.h"
#include "api/test/video/function_video_encoder_factory.h"
#include "api/units/time_delta.h"
#include "api/units/timestamp.h"
#include "api/video/builtin_video_bitrate_allocator_factory.h"
#include "api/video/video_bitrate_allocator_factory.h"
#include "api/video/video_codec_type.h"
#include "api/video/video_frame.h"
#include "api/video/video_sink_interface.h"
#include "api/video/video_source_interface.h"
#include "api/video_codecs/sdp_video_format.h"
#include "api/video_codecs/video_encoder.h"
#include "api/video_codecs/video_encoder_factory.h"
#include "audio/audio_send_stream.h"
#include "call/adaptation/test/fake_resource.h"
#include "call/audio_receive_stream.h"
#include "call/audio_send_stream.h"
#include "call/audio_state.h"
#include "call/call_config.h"
#include "call/flexfec_receive_stream.h"
#include "call/test/blocking_release_video_encoder.h"
#include "call/video_receive_stream.h"
#include "call/video_send_stream.h"
#include "logging/rtc_event_log/events/rtc_event_rtp_packet_incoming.h"
#include "logging/rtc_event_log/mock/mock_rtc_event_log.h"
#include "modules/audio_device/include/mock_audio_device.h"
#include "modules/audio_processing/include/mock_audio_processing.h"
#include "modules/rtp_rtcp/include/rtp_rtcp_defines.h"
#include "modules/rtp_rtcp/source/rtp_packet_received.h"
#include "rtc_base/event.h"
#include "test/create_test_environment.h"
#include "test/fake_encoder.h"
#include "test/fake_videorenderer.h"
#include "test/frame_forwarder.h"
#include "test/gmock.h"
#include "test/gtest.h"
#include "test/mock_audio_decoder_factory.h"
#include "test/mock_transport.h"
#include "test/run_loop.h"
#include "test/time_controller/simulated_time_controller.h"
#include "video/config/video_encoder_config.h"

namespace webrtc {
namespace {

using test::FakeEncoder;
using test::FunctionVideoEncoderFactory;
using test::MockAudioDeviceModule;
using test::MockAudioMixer;
using test::MockAudioProcessing;
using test::RunLoop;
using ::testing::MockFunction;
using ::testing::NiceMock;

struct CallHelper {
  explicit CallHelper(bool use_null_audio_processing) {
    AudioState::Config audio_state_config;
    audio_state_config.audio_mixer = make_ref_counted<MockAudioMixer>();
    audio_state_config.audio_processing =
        use_null_audio_processing
            ? nullptr
            : make_ref_counted<NiceMock<MockAudioProcessing>>();
    audio_state_config.audio_device_module =
        make_ref_counted<MockAudioDeviceModule>();
    CallConfig config = CallConfig::CreateSingleThreaded(
        CreateTestEnvironment({.event_log = &log_}));
    config.audio_state = AudioState::Create(audio_state_config);
    call_ = Call::Create(std::move(config));
  }

  Call* operator->() { return call_.get(); }

  MockRtcEventLog& log() { return log_; }

 private:
  RunLoop loop_;
  MockRtcEventLog log_;
  std::unique_ptr<Call> call_;
};

scoped_refptr<Resource> FindResourceWhoseNameContains(
    const std::vector<scoped_refptr<Resource>>& resources,
    absl::string_view name_contains) {
  for (const auto& resource : resources) {
    if (resource->Name().find(std::string(name_contains)) != std::string::npos)
      return resource;
  }
  return nullptr;
}

}  // namespace

TEST(CallTest, ConstructDestruct) {
  for (bool use_null_audio_processing : {false, true}) {
    CallHelper call(use_null_audio_processing);
  }
}

TEST(CallTest, CreateDestroy_AudioSendStream) {
  for (bool use_null_audio_processing : {false, true}) {
    CallHelper call(use_null_audio_processing);
    MockTransport send_transport;
    AudioSendStream::Config config(&send_transport);
    config.rtp.ssrc = 42;
    AudioSendStream* stream = call->CreateAudioSendStream(config);
    EXPECT_NE(stream, nullptr);
    call->DestroyAudioSendStream(stream);
  }
}

TEST(CallTest, CreateDestroy_AudioReceiveStream) {
  for (bool use_null_audio_processing : {false, true}) {
    CallHelper call(use_null_audio_processing);
    AudioReceiveStreamInterface::Config config;
    MockTransport rtcp_send_transport;
    config.rtp.remote_ssrc = 42;
    config.rtcp_send_transport = &rtcp_send_transport;
    config.decoder_factory = make_ref_counted<MockAudioDecoderFactory>();
    AudioReceiveStreamInterface* stream =
        call->CreateAudioReceiveStream(std::move(config));
    EXPECT_NE(stream, nullptr);
    call->DestroyAudioReceiveStream(stream);
  }
}

TEST(CallTest, CreateDestroy_AudioSendStreams) {
  for (bool use_null_audio_processing : {false, true}) {
    CallHelper call(use_null_audio_processing);
    MockTransport send_transport;
    AudioSendStream::Config config(&send_transport);
    std::list<AudioSendStream*> streams;
    for (int i = 0; i < 2; ++i) {
      for (uint32_t ssrc = 0; ssrc < 1234567; ssrc += 34567) {
        config.rtp.ssrc = ssrc;
        AudioSendStream* stream = call->CreateAudioSendStream(config);
        EXPECT_NE(stream, nullptr);
        if (ssrc & 1) {
          streams.push_back(stream);
        } else {
          streams.push_front(stream);
        }
      }
      for (auto s : streams) {
        call->DestroyAudioSendStream(s);
      }
      streams.clear();
    }
  }
}

TEST(CallTest, CreateDestroy_AudioReceiveStreams) {
  for (bool use_null_audio_processing : {false, true}) {
    CallHelper call(use_null_audio_processing);
    MockTransport rtcp_send_transport;
    auto decoder_factory = make_ref_counted<MockAudioDecoderFactory>();
    std::list<AudioReceiveStreamInterface*> streams;
    for (int i = 0; i < 2; ++i) {
      for (uint32_t ssrc = 0; ssrc < 1234567; ssrc += 34567) {
        AudioReceiveStreamInterface::Config config;
        config.rtcp_send_transport = &rtcp_send_transport;
        config.decoder_factory = decoder_factory;
        config.rtp.remote_ssrc = ssrc;
        AudioReceiveStreamInterface* stream =
            call->CreateAudioReceiveStream(std::move(config));
        EXPECT_NE(stream, nullptr);
        if (ssrc & 1) {
          streams.push_back(stream);
        } else {
          streams.push_front(stream);
        }
      }
      for (auto s : streams) {
        call->DestroyAudioReceiveStream(s);
      }
      streams.clear();
    }
  }
}

TEST(CallTest, CreateDestroy_FlexfecReceiveStream) {
  for (bool use_null_audio_processing : {false, true}) {
    CallHelper call(use_null_audio_processing);
    MockTransport rtcp_send_transport;
    FlexfecReceiveStream::Config config(&rtcp_send_transport);
    config.payload_type = 118;
    config.remote_ssrc = 38837212;
    config.protected_media_ssrcs = {27273};

    FlexfecReceiveStream* stream = call->CreateFlexfecReceiveStream(config);
    EXPECT_NE(stream, nullptr);
    call->DestroyFlexfecReceiveStream(stream);
  }
}

TEST(CallTest, CreateDestroy_FlexfecReceiveStreams) {
  for (bool use_null_audio_processing : {false, true}) {
    CallHelper call(use_null_audio_processing);
    MockTransport rtcp_send_transport;
    FlexfecReceiveStream::Config config(&rtcp_send_transport);
    config.payload_type = 118;
    std::list<FlexfecReceiveStream*> streams;

    for (int i = 0; i < 2; ++i) {
      for (uint32_t ssrc = 0; ssrc < 1234567; ssrc += 34567) {
        config.remote_ssrc = ssrc;
        config.protected_media_ssrcs = {ssrc + 1};
        FlexfecReceiveStream* stream = call->CreateFlexfecReceiveStream(config);
        EXPECT_NE(stream, nullptr);
        if (ssrc & 1) {
          streams.push_back(stream);
        } else {
          streams.push_front(stream);
        }
      }
      for (auto s : streams) {
        call->DestroyFlexfecReceiveStream(s);
      }
      streams.clear();
    }
  }
}

TEST(CallTest, MultipleFlexfecReceiveStreamsProtectingSingleVideoStream) {
  for (bool use_null_audio_processing : {false, true}) {
    CallHelper call(use_null_audio_processing);
    MockTransport rtcp_send_transport;
    FlexfecReceiveStream::Config config(&rtcp_send_transport);
    config.payload_type = 118;
    config.protected_media_ssrcs = {1324234};
    FlexfecReceiveStream* stream;
    std::list<FlexfecReceiveStream*> streams;

    config.remote_ssrc = 838383;
    stream = call->CreateFlexfecReceiveStream(config);
    EXPECT_NE(stream, nullptr);
    streams.push_back(stream);

    config.remote_ssrc = 424993;
    stream = call->CreateFlexfecReceiveStream(config);
    EXPECT_NE(stream, nullptr);
    streams.push_back(stream);

    config.remote_ssrc = 99383;
    stream = call->CreateFlexfecReceiveStream(config);
    EXPECT_NE(stream, nullptr);
    streams.push_back(stream);

    config.remote_ssrc = 5548;
    stream = call->CreateFlexfecReceiveStream(config);
    EXPECT_NE(stream, nullptr);
    streams.push_back(stream);

    for (auto s : streams) {
      call->DestroyFlexfecReceiveStream(s);
    }
  }
}

TEST(CallTest,
     DeliverRtpPacketOfTypeAudioTriggerOnUndemuxablePacketHandlerIfNotDemuxed) {
  CallHelper call(/*use_null_audio_processing=*/false);
  MockFunction<bool(const RtpPacketReceived& parsed_packet)>
      un_demuxable_packet_handler;

  RtpPacketReceived packet;
  packet.set_arrival_time(Timestamp::Millis(1));
  EXPECT_CALL(un_demuxable_packet_handler, Call);
  call->Receiver()->DeliverRtpPacket(
      MediaType::AUDIO, packet, un_demuxable_packet_handler.AsStdFunction());
}

TEST(CallTest,
     DeliverRtpPacketOfTypeVideoTriggerOnUndemuxablePacketHandlerIfNotDemuxed) {
  CallHelper call(/*use_null_audio_processing=*/false);
  MockFunction<bool(const RtpPacketReceived& parsed_packet)>
      un_demuxable_packet_handler;

  RtpPacketReceived packet;
  packet.set_arrival_time(Timestamp::Millis(1));
  EXPECT_CALL(un_demuxable_packet_handler, Call);
  call->Receiver()->DeliverRtpPacket(
      MediaType::VIDEO, packet, un_demuxable_packet_handler.AsStdFunction());
}

TEST(CallTest,
     DeliverRtpPacketOfTypeAnyDoesNotTriggerOnUndemuxablePacketHandler) {
  CallHelper call(/*use_null_audio_processing=*/false);
  MockFunction<bool(const RtpPacketReceived& parsed_packet)>
      un_demuxable_packet_handler;

  RtpPacketReceived packet;
  packet.set_arrival_time(Timestamp::Millis(1));
  EXPECT_CALL(un_demuxable_packet_handler, Call).Times(0);
  call->Receiver()->DeliverRtpPacket(
      MediaType::ANY, packet, un_demuxable_packet_handler.AsStdFunction());
}

TEST(CallTest, RecreatingAudioStreamWithSameSsrcReusesRtpState) {
  constexpr uint32_t kSSRC = 12345;
  for (bool use_null_audio_processing : {false, true}) {
    CallHelper call(use_null_audio_processing);

    auto create_stream_and_get_rtp_state = [&](uint32_t ssrc) {
      MockTransport send_transport;
      AudioSendStream::Config config(&send_transport);
      config.rtp.ssrc = ssrc;
      AudioSendStream* stream = call->CreateAudioSendStream(config);
      const RtpState rtp_state =
          static_cast<internal::AudioSendStream*>(stream)->GetRtpState();
      call->DestroyAudioSendStream(stream);
      return rtp_state;
    };

    const RtpState rtp_state1 = create_stream_and_get_rtp_state(kSSRC);
    const RtpState rtp_state2 = create_stream_and_get_rtp_state(kSSRC);

    EXPECT_EQ(rtp_state1.sequence_number, rtp_state2.sequence_number);
    EXPECT_EQ(rtp_state1.start_timestamp, rtp_state2.start_timestamp);
    EXPECT_EQ(rtp_state1.timestamp, rtp_state2.timestamp);
    EXPECT_EQ(rtp_state1.capture_time, rtp_state2.capture_time);
    EXPECT_EQ(rtp_state1.last_timestamp_time, rtp_state2.last_timestamp_time);
  }
}

TEST(CallTest, AddAdaptationResourceAfterCreatingVideoSendStream) {
  // Factories must outlive `call` when async encoder shutdown is enabled.
  FunctionVideoEncoderFactory fake_encoder_factory(
      [](const Environment& env, const SdpVideoFormat& /* format */) {
        return std::make_unique<FakeEncoder>(env);
      });
  auto bitrate_allocator_factory = CreateBuiltinVideoBitrateAllocatorFactory();
  MockTransport send_transport;
  CallHelper call(true);
  // Create a VideoSendStream.
  VideoSendStream::Config config(&send_transport);
  config.rtp.payload_type = 110;
  config.rtp.ssrcs = {42};
  config.encoder_settings.encoder_factory = &fake_encoder_factory;
  config.encoder_settings.bitrate_allocator_factory =
      bitrate_allocator_factory.get();
  VideoEncoderConfig encoder_config;
  encoder_config.max_bitrate_bps = 1337;
  VideoSendStream* stream1 =
      call->CreateVideoSendStream(config.Copy(), encoder_config.Copy());
  EXPECT_NE(stream1, nullptr);
  config.rtp.ssrcs = {43};
  VideoSendStream* stream2 =
      call->CreateVideoSendStream(config.Copy(), encoder_config.Copy());
  EXPECT_NE(stream2, nullptr);
  // Add a fake resource.
  auto fake_resource = FakeResource::Create("FakeResource");
  call->AddAdaptationResource(fake_resource);
  // An adapter resource mirroring the `fake_resource` should now be present on
  // both streams. That the adapters forward usage measurements is covered by
  // BroadcastResourceListenerTest.
  EXPECT_TRUE(FindResourceWhoseNameContains(stream1->GetAdaptationResources(),
                                            fake_resource->Name()));
  EXPECT_TRUE(FindResourceWhoseNameContains(stream2->GetAdaptationResources(),
                                            fake_resource->Name()));
  call->DestroyVideoSendStream(stream1);
  call->DestroyVideoSendStream(stream2);
}

TEST(CallTest, AddAdaptationResourceBeforeCreatingVideoSendStream) {
  // Factories must outlive `call` when async encoder shutdown is enabled.
  FunctionVideoEncoderFactory fake_encoder_factory(
      [](const Environment& env, const SdpVideoFormat& /* format */) {
        return std::make_unique<FakeEncoder>(env);
      });
  auto bitrate_allocator_factory = CreateBuiltinVideoBitrateAllocatorFactory();
  MockTransport send_transport;
  CallHelper call(true);
  // Add a fake resource.
  auto fake_resource = FakeResource::Create("FakeResource");
  call->AddAdaptationResource(fake_resource);
  // Create a VideoSendStream.
  VideoSendStream::Config config(&send_transport);
  config.rtp.payload_type = 110;
  config.rtp.ssrcs = {42};
  config.encoder_settings.encoder_factory = &fake_encoder_factory;
  config.encoder_settings.bitrate_allocator_factory =
      bitrate_allocator_factory.get();
  VideoEncoderConfig encoder_config;
  encoder_config.max_bitrate_bps = 1337;
  VideoSendStream* stream1 =
      call->CreateVideoSendStream(config.Copy(), encoder_config.Copy());
  EXPECT_NE(stream1, nullptr);
  config.rtp.ssrcs = {43};
  VideoSendStream* stream2 =
      call->CreateVideoSendStream(config.Copy(), encoder_config.Copy());
  EXPECT_NE(stream2, nullptr);
  // An adapter resource mirroring the `fake_resource` should be present on both
  // streams. That the adapters forward usage measurements is covered by
  // BroadcastResourceListenerTest.
  EXPECT_TRUE(FindResourceWhoseNameContains(stream1->GetAdaptationResources(),
                                            fake_resource->Name()));
  EXPECT_TRUE(FindResourceWhoseNameContains(stream2->GetAdaptationResources(),
                                            fake_resource->Name()));
  call->DestroyVideoSendStream(stream1);
  call->DestroyVideoSendStream(stream2);
}

MATCHER_P(IsRtcEventRtpPacketIncomingPtrWithSsrc, ssrc, "") {
  if (!arg) {
    return false;
  }
  if (arg->GetType() != RtcEvent::Type::RtpPacketIncoming) {
    return false;
  }
  RtcEventRtpPacketIncoming* event =
      static_cast<RtcEventRtpPacketIncoming*>(arg);

  return event->Ssrc() == ssrc;
}

class CallRtcEventLogTest : public ::testing::Test {
 protected:
  static constexpr uint32_t kUnknownSsrc = 1111;
  static constexpr uint32_t kAudioSsrc = 2222;
  static constexpr uint32_t kVideoSsrc = 3333;
  static constexpr uint32_t kVideoRtxSsrc = 4444;
  static constexpr uint32_t kVideoFlexfecSsrc = 5555;

  CallRtcEventLogTest()
      : call_(/*use_null_audio_processing=*/false),
        base_packet_(/*extensions=*/nullptr,
                     /*arrival_time=*/Timestamp::Zero()),
        audio_decoder_factory_(MockAudioDecoderFactory::CreateEmptyFactory()) {
    // Undemuxable base packet.
    base_packet_.SetSsrc(kUnknownSsrc);

    // Audio.
    AudioReceiveStreamInterface::Config audio_config;
    audio_config.rtp.remote_ssrc = kAudioSsrc;
    // Needed for DCHECKs.
    audio_config.rtcp_send_transport = &transport_;
    audio_config.decoder_factory = audio_decoder_factory_;
    audio_stream_ = call_->CreateAudioReceiveStream(std::move(audio_config));

    // Video.
    VideoReceiveStreamInterface::Config video_config(&transport_);
    video_config.rtp.remote_ssrc = kVideoSsrc;
    video_config.rtp.rtx_ssrc = kVideoRtxSsrc;
    // Needed for DCHECKs.
    video_config.decoders.emplace_back(SdpVideoFormat("VP8"),
                                       /*payload_type=*/96);
    video_config.decoder_factory = &video_decoder_factory_;
    video_config.renderer = &renderer_;
    video_stream_ = call_->CreateVideoReceiveStream(std::move(video_config));

    // Flexfec.
    FlexfecReceiveStream::Config flexfec_config(&transport_);
    flexfec_config.remote_ssrc = kVideoFlexfecSsrc;
    flexfec_stream_ = call_->CreateFlexfecReceiveStream(flexfec_config);
  }
  ~CallRtcEventLogTest() override {
    call_->DestroyFlexfecReceiveStream(flexfec_stream_);
    call_->DestroyVideoReceiveStream(video_stream_);
    call_->DestroyAudioReceiveStream(audio_stream_);
  }

  CallHelper call_;
  MockFunction<bool(const RtpPacketReceived& parsed_packet)>
      un_demuxable_packet_handler_;
  RtpPacketReceived base_packet_;
  MockTransport transport_;
  scoped_refptr<AudioDecoderFactory> audio_decoder_factory_;
  MockVideoDecoderFactory video_decoder_factory_;
  test::FakeVideoRenderer renderer_;
  AudioReceiveStreamInterface* audio_stream_ = nullptr;
  VideoReceiveStreamInterface* video_stream_ = nullptr;
  FlexfecReceiveStream* flexfec_stream_ = nullptr;
};

TEST_F(CallRtcEventLogTest, LogsRtpPacketIncomingForUndemuxablePacketAnyType) {
  RtpPacketReceived unknown_packet = base_packet_;

  EXPECT_CALL(call_.log(),
              LogProxy(IsRtcEventRtpPacketIncomingPtrWithSsrc(kUnknownSsrc)));
  call_->Receiver()->DeliverRtpPacket(
      MediaType::ANY, unknown_packet,
      un_demuxable_packet_handler_.AsStdFunction());
}

TEST_F(CallRtcEventLogTest,
       LogsRtpPacketIncomingForUndemuxablePacketAudioType) {
  RtpPacketReceived unknown_packet = base_packet_;

  EXPECT_CALL(call_.log(),
              LogProxy(IsRtcEventRtpPacketIncomingPtrWithSsrc(kUnknownSsrc)));
  call_->Receiver()->DeliverRtpPacket(
      MediaType::AUDIO, unknown_packet,
      un_demuxable_packet_handler_.AsStdFunction());
}

TEST_F(CallRtcEventLogTest,
       LogsRtpPacketIncomingForUndemuxablePacketVideoType) {
  RtpPacketReceived unknown_packet = base_packet_;

  EXPECT_CALL(call_.log(),
              LogProxy(IsRtcEventRtpPacketIncomingPtrWithSsrc(kUnknownSsrc)));
  call_->Receiver()->DeliverRtpPacket(
      MediaType::VIDEO, unknown_packet,
      un_demuxable_packet_handler_.AsStdFunction());
}

TEST_F(CallRtcEventLogTest, LogsRtpPacketIncomingForAudioPacket) {
  RtpPacketReceived audio_packet = base_packet_;
  audio_packet.SetSsrc(kAudioSsrc);

  EXPECT_CALL(call_.log(),
              LogProxy(IsRtcEventRtpPacketIncomingPtrWithSsrc(kAudioSsrc)));
  call_->Receiver()->DeliverRtpPacket(
      MediaType::AUDIO, audio_packet,
      un_demuxable_packet_handler_.AsStdFunction());
}

TEST_F(CallRtcEventLogTest, LogsRtpPacketIncomingForVideoPacket) {
  RtpPacketReceived video_packet = base_packet_;
  video_packet.SetSsrc(kVideoSsrc);

  EXPECT_CALL(call_.log(),
              LogProxy(IsRtcEventRtpPacketIncomingPtrWithSsrc(kVideoSsrc)));
  call_->Receiver()->DeliverRtpPacket(
      MediaType::VIDEO, video_packet,
      un_demuxable_packet_handler_.AsStdFunction());
}

TEST_F(CallRtcEventLogTest, LogsRtpPacketIncomingForVideoRtxPacket) {
  RtpPacketReceived rtx_packet = base_packet_;
  rtx_packet.SetSsrc(kVideoRtxSsrc);

  EXPECT_CALL(call_.log(),
              LogProxy(IsRtcEventRtpPacketIncomingPtrWithSsrc(kVideoRtxSsrc)));
  call_->Receiver()->DeliverRtpPacket(
      MediaType::VIDEO, rtx_packet,
      un_demuxable_packet_handler_.AsStdFunction());
}

TEST_F(CallRtcEventLogTest, LogsRtpPacketIncomingForVideoFlexfecPacket) {
  RtpPacketReceived flexfec_packet = base_packet_;
  flexfec_packet.SetSsrc(kVideoFlexfecSsrc);

  EXPECT_CALL(
      call_.log(),
      LogProxy(IsRtcEventRtpPacketIncomingPtrWithSsrc(kVideoFlexfecSsrc)));
  call_->Receiver()->DeliverRtpPacket(
      MediaType::VIDEO, flexfec_packet,
      un_demuxable_packet_handler_.AsStdFunction());
}

TEST(CallTest, HandlesAudioSyncGroupUpdate) {
  // Set up a call with an audio stream and a video stream in the same sync
  // group.
  GlobalSimulatedTimeController time_controller(Timestamp::Seconds(1));
  Environment env = CreateTestEnvironment({.time = &time_controller});

  AudioState::Config audio_state_config;
  audio_state_config.audio_mixer = make_ref_counted<MockAudioMixer>();
  audio_state_config.audio_device_module =
      make_ref_counted<MockAudioDeviceModule>();
  CallConfig config = CallConfig::CreateSingleThreaded(env);
  config.audio_state = AudioState::Create(audio_state_config);
  std::unique_ptr<Call> call(Call::Create(std::move(config)));

  AudioReceiveStreamInterface::Config audio_config;
  MockTransport rtcp_send_transport;
  audio_config.rtp.remote_ssrc = 42;
  audio_config.rtcp_send_transport = &rtcp_send_transport;
  audio_config.decoder_factory = make_ref_counted<MockAudioDecoderFactory>();
  audio_config.sync_group = "group1";
  AudioReceiveStreamInterface* audio_stream =
      call->CreateAudioReceiveStream(std::move(audio_config));
  ASSERT_NE(audio_stream, nullptr);

  MockTransport video_rtcp_transport;
  test::FakeVideoRenderer video_renderer;
  VideoReceiveStreamInterface::Config video_config(&video_rtcp_transport);
  video_config.rtp.remote_ssrc = 43;
  video_config.sync_group = "group1";
  video_config.renderer = &video_renderer;
  MockVideoDecoderFactory video_decoder_factory;
  video_config.decoder_factory = &video_decoder_factory;
  VideoReceiveStreamInterface::Decoder decoder;
  decoder.payload_type = 96;
  decoder.video_format = SdpVideoFormat("VP8");
  video_config.decoders.push_back(decoder);
  VideoReceiveStreamInterface* video_stream =
      call->CreateVideoReceiveStream(std::move(video_config));
  ASSERT_NE(video_stream, nullptr);

  // Move the audio stream to a new sync group and then remove it.
  call->OnUpdateSyncGroup(*audio_stream, "group2");
  call->DestroyAudioReceiveStream(audio_stream);

  // The video stream should not be affected.
  time_controller.AdvanceTime(TimeDelta::Seconds(2));
  call->DestroyVideoReceiveStream(video_stream);
}

namespace {

class DestroyTrackingEncoderFactory final : public VideoEncoderFactory {
 public:
  DestroyTrackingEncoderFactory(std::unique_ptr<VideoEncoderFactory> inner,
                                Event* encoder_destroyed,
                                Event* factory_destroyed,
                                bool* encoder_destroyed_before_factory,
                                RunLoop* loop_to_quit = nullptr)
      : inner_(std::move(inner)),
        encoder_destroyed_(encoder_destroyed),
        factory_destroyed_(factory_destroyed),
        encoder_destroyed_before_factory_(encoder_destroyed_before_factory),
        loop_to_quit_(loop_to_quit) {}

  ~DestroyTrackingEncoderFactory() override {
    *encoder_destroyed_before_factory_ =
        encoder_destroyed_->Wait(TimeDelta::Zero());
    factory_destroyed_->Set();
    if (loop_to_quit_ != nullptr) {
      loop_to_quit_->Quit();
    }
  }

  std::vector<SdpVideoFormat> GetSupportedFormats() const override {
    return inner_->GetSupportedFormats();
  }

  std::unique_ptr<VideoEncoder> Create(const Environment& env,
                                       const SdpVideoFormat& format) override {
    return inner_->Create(env, format);
  }

 private:
  std::unique_ptr<VideoEncoderFactory> inner_;
  Event* const encoder_destroyed_;
  Event* const factory_destroyed_;
  bool* const encoder_destroyed_before_factory_;
  RunLoop* const loop_to_quit_;
};

VideoSendStream* CreateVp8SendStream(
    Call* call,
    MockTransport* transport,
    VideoEncoderFactory* encoder_factory,
    VideoBitrateAllocatorFactory* bitrate_allocator_factory,
    uint32_t ssrc) {
  VideoSendStream::Config send_config(transport);
  send_config.rtp.payload_name = "VP8";
  send_config.rtp.payload_type = 110;
  send_config.rtp.ssrcs = {ssrc};
  send_config.encoder_settings.encoder_factory = encoder_factory;
  send_config.encoder_settings.bitrate_allocator_factory =
      bitrate_allocator_factory;

  VideoEncoderConfig encoder_config;
  encoder_config.codec_type = kVideoCodecVP8;
  encoder_config.video_format = SdpVideoFormat("VP8");
  encoder_config.number_of_streams = 1;
  encoder_config.max_bitrate_bps = 300'000;
  encoder_config.simulcast_layers.resize(1);
  encoder_config.simulcast_layers[0].active = true;

  return call->CreateVideoSendStream(std::move(send_config),
                                     std::move(encoder_config));
}

class CallAsyncStopTest : public ::testing::Test {
 protected:
  struct EncoderEvents {
    Event init_done;
    Event release_started;
    Event unblock_release;
    Event release_finished{/*manual_reset=*/true, /*initially_signaled=*/false};
    Event destroyed{/*manual_reset=*/true, /*initially_signaled=*/false};

    test::BlockingReleaseVideoEncoder::Events AsBlockingEvents() {
      return {.init_done = &init_done,
              .release_started = &release_started,
              .unblock_release = &unblock_release,
              .release_finished = &release_finished,
              .destroyed = &destroyed};
    }
  };

  struct StartedStream {
    VideoSendStream* stream = nullptr;
    std::unique_ptr<test::FrameForwarder> source;
  };

  CallAsyncStopTest()
      : env_(CreateTestEnvironment(
            {.field_trials = "WebRTC-VideoStreamEncoderAsyncStop/Enabled/"})),
        bitrate_allocator_factory_(CreateBuiltinVideoBitrateAllocatorFactory()),
        call_(Call::Create(CallConfig::CreateSingleThreaded(env_))) {
    call_->SignalChannelNetworkState(MediaType::VIDEO, kNetworkUp);
  }

  ~CallAsyncStopTest() override { ResetCall(); }

  void ResetCall() {
    call_.reset();
    main_loop_.Flush();
  }

  std::unique_ptr<VideoEncoderFactory> MakeBlockingEncoderFactory(
      EncoderEvents* events) {
    return std::make_unique<FunctionVideoEncoderFactory>(
        [events](const Environment& encoder_env,
                 const SdpVideoFormat& /*format*/) {
          return std::make_unique<test::BlockingReleaseVideoEncoder>(
              encoder_env, events->AsBlockingEvents());
        });
  }

  VideoSendStream* CreateStream(VideoEncoderFactory* encoder_factory,
                                uint32_t ssrc = 42) {
    return CreateVp8SendStream(call_.get(), &send_transport_, encoder_factory,
                               bitrate_allocator_factory_.get(), ssrc);
  }

  StartedStream StartStreamAndWaitForInit(VideoEncoderFactory* encoder_factory,
                                          Event* init_done,
                                          uint32_t ssrc = 42) {
    VideoSendStream* stream = CreateStream(encoder_factory, ssrc);
    auto source = std::make_unique<test::FrameForwarder>();
    stream->SetSource(source.get(), DegradationPreference::MAINTAIN_FRAMERATE);
    stream->Start();
    source->IncomingCapturedFrame(test::CreateBlackVideoFrame(320, 240, 1000));
    EXPECT_TRUE(init_done->Wait(TimeDelta::Seconds(5)));
    return {stream, std::move(source)};
  }

  // Runs `fn` with a delayed watchdog on a separate task queue that unblocks
  // `unblock_release`, so a blocking regression fails with a clear message
  // instead of hanging until the global test timeout.
  template <typename Fn>
  void ExpectNonBlocking(Event* unblock_release, Fn&& fn) {
    std::atomic<bool> watchdog_triggered{false};
    {
      std::unique_ptr<TaskQueueBase, TaskQueueDeleter> watchdog_queue =
          env_.task_queue_factory().CreateTaskQueue(
              "AsyncStopWatchdog", TaskQueueFactory::Priority::kNormal);
      watchdog_queue->PostDelayedTask(
          [unblock_release, &watchdog_triggered] {
            watchdog_triggered.store(true);
            unblock_release->Set();
          },
          TimeDelta::Seconds(5));
      std::forward<Fn>(fn)();
    }
    EXPECT_FALSE(watchdog_triggered.load())
        << "DestroyVideoSendStream() blocked until the watchdog unblocked "
           "Release()";
  }

  void DestroyStreamNonBlocking(VideoSendStream* stream,
                                Event* unblock_release) {
    ExpectNonBlocking(unblock_release,
                      [&] { call_->DestroyVideoSendStream(stream); });
  }

  void DestroyStreamWithKeepAliveNonBlocking(
      VideoSendStream* stream,
      std::unique_ptr<VideoEncoderFactory> keep_alive,
      Event* unblock_release) {
    ExpectNonBlocking(unblock_release, [&] {
      call_->DestroyVideoSendStreamWithKeepAlive(stream, std::move(keep_alive));
    });
  }

  RunLoop main_loop_;
  Environment env_;
  std::unique_ptr<VideoBitrateAllocatorFactory> bitrate_allocator_factory_;
  NiceMock<MockTransport> send_transport_;
  std::unique_ptr<Call> call_;
};

}  // namespace

TEST_F(CallAsyncStopTest,
       DestroyVideoSendStreamIsNonBlockingWhenAsyncStopEnabled) {
  EncoderEvents encoder;
  auto encoder_factory = MakeBlockingEncoderFactory(&encoder);
  StartedStream started =
      StartStreamAndWaitForInit(encoder_factory.get(), &encoder.init_done);

  DestroyStreamNonBlocking(started.stream, &encoder.unblock_release);
  EXPECT_TRUE(encoder.release_started.Wait(TimeDelta::Seconds(5)));

  encoder.unblock_release.Set();
  EXPECT_TRUE(encoder.release_finished.Wait(TimeDelta::Seconds(5)));
  EXPECT_TRUE(encoder.destroyed.Wait(TimeDelta::Seconds(5)));
  ResetCall();
}

TEST_F(CallAsyncStopTest,
       DestroyVideoSendStreamKeepsEncoderFactoryAliveUntilEncoderDestroyed) {
  EncoderEvents encoder;
  Event factory_destroyed(/*manual_reset=*/true, /*initially_signaled=*/false);
  bool encoder_destroyed_before_factory = false;
  auto encoder_factory = std::make_unique<DestroyTrackingEncoderFactory>(
      MakeBlockingEncoderFactory(&encoder), &encoder.destroyed,
      &factory_destroyed, &encoder_destroyed_before_factory, &main_loop_);
  StartedStream started =
      StartStreamAndWaitForInit(encoder_factory.get(), &encoder.init_done);

  DestroyStreamWithKeepAliveNonBlocking(
      started.stream, std::move(encoder_factory), &encoder.unblock_release);
  EXPECT_TRUE(encoder.release_started.Wait(TimeDelta::Seconds(5)));
  EXPECT_FALSE(factory_destroyed.Wait(TimeDelta::Zero()));

  encoder.unblock_release.Set();
  main_loop_.RunFor(TimeDelta::Seconds(5));
  EXPECT_TRUE(factory_destroyed.Wait(TimeDelta::Zero()));
  EXPECT_TRUE(encoder_destroyed_before_factory);
  ResetCall();
}

TEST_F(CallAsyncStopTest,
       DestroyVideoSendStreamKeepsEncoderFactoryAliveAcrossOutOfOrderDrain) {
  EncoderEvents encoder;
  Event factory_destroyed(/*manual_reset=*/true, /*initially_signaled=*/false);
  bool encoder_destroyed_before_factory = false;
  auto encoder_factory = std::make_unique<DestroyTrackingEncoderFactory>(
      MakeBlockingEncoderFactory(&encoder), &encoder.destroyed,
      &factory_destroyed, &encoder_destroyed_before_factory, &main_loop_);
  VideoEncoderFactory* raw_factory = encoder_factory.get();
  StartedStream started1 =
      StartStreamAndWaitForInit(raw_factory, &encoder.init_done);

  // Simulate an intermediate stream recreation: `stream1` retires without
  // taking ownership of the shared factory while blocked in `Release()`.
  DestroyStreamNonBlocking(started1.stream, &encoder.unblock_release);
  EXPECT_TRUE(encoder.release_started.Wait(TimeDelta::Seconds(5)));

  // Create `stream2` referencing the same factory, then destroy it handing over
  // ownership. Its empty encoder queue drains ahead of `stream1`'s blocked
  // queue, yet `encoder_factory` must stay alive until `stream1` finishes.
  VideoSendStream* stream2 = CreateStream(raw_factory);
  call_->DestroyVideoSendStreamWithKeepAlive(stream2,
                                             std::move(encoder_factory));

  main_loop_.RunFor(TimeDelta::Millis(50));
  EXPECT_FALSE(encoder.destroyed.Wait(TimeDelta::Zero()));
  EXPECT_FALSE(factory_destroyed.Wait(TimeDelta::Zero()));

  encoder.unblock_release.Set();
  main_loop_.RunFor(TimeDelta::Seconds(5));
  EXPECT_TRUE(factory_destroyed.Wait(TimeDelta::Zero()));
  EXPECT_TRUE(encoder_destroyed_before_factory);
  ResetCall();
}

TEST_F(CallAsyncStopTest,
       DestroyingCallBlocksUntilAsyncStoppedEncoderFinishesRelease) {
  EncoderEvents encoder;
  Event factory_destroyed(/*manual_reset=*/true, /*initially_signaled=*/false);
  bool encoder_destroyed_before_factory = false;
  auto encoder_factory = std::make_unique<DestroyTrackingEncoderFactory>(
      MakeBlockingEncoderFactory(&encoder), &encoder.destroyed,
      &factory_destroyed, &encoder_destroyed_before_factory);
  StartedStream started =
      StartStreamAndWaitForInit(encoder_factory.get(), &encoder.init_done);

  // Destroy the stream so `Release()` blocks on `unblock_release`, then
  // destroy `Call` immediately without pumping `main_loop_`. `~Call()` must
  // block until `Release()`, encoder destruction, and factory destruction
  // complete in order.
  DestroyStreamWithKeepAliveNonBlocking(
      started.stream, std::move(encoder_factory), &encoder.unblock_release);
  EXPECT_TRUE(encoder.release_started.Wait(TimeDelta::Seconds(5)));

  Event destroying_call;
  std::unique_ptr<TaskQueueBase, TaskQueueDeleter> unblock_queue =
      env_.task_queue_factory().CreateTaskQueue(
          "UnblockRelease", TaskQueueFactory::Priority::kNormal);
  unblock_queue->PostTask([&] {
    EXPECT_TRUE(destroying_call.Wait(TimeDelta::Seconds(5)));
    encoder.unblock_release.Set();
  });

  destroying_call.Set();
  call_.reset();

  EXPECT_TRUE(encoder.release_finished.Wait(TimeDelta::Zero()));
  EXPECT_TRUE(encoder.destroyed.Wait(TimeDelta::Zero()));
  EXPECT_TRUE(factory_destroyed.Wait(TimeDelta::Zero()));
  EXPECT_TRUE(encoder_destroyed_before_factory);
  unblock_queue.reset();
  main_loop_.Flush();
}

TEST_F(CallAsyncStopTest,
       DestroyingCallFlushesMultipleOutOfOrderRetiredQueues) {
  EncoderEvents encoder1;
  EncoderEvents encoder2;
  std::atomic<int> created_count{0};
  FunctionVideoEncoderFactory encoder_factory(
      [&](const Environment& encoder_env, const SdpVideoFormat& /*format*/) {
        EncoderEvents& events = (++created_count == 1) ? encoder1 : encoder2;
        return std::make_unique<test::BlockingReleaseVideoEncoder>(
            encoder_env, events.AsBlockingEvents());
      });

  StartedStream started1 =
      StartStreamAndWaitForInit(&encoder_factory, &encoder1.init_done,
                                /*ssrc=*/42);
  StartedStream started2 =
      StartStreamAndWaitForInit(&encoder_factory, &encoder2.init_done,
                                /*ssrc=*/43);

  DestroyStreamNonBlocking(started1.stream, &encoder1.unblock_release);
  DestroyStreamNonBlocking(started2.stream, &encoder2.unblock_release);
  EXPECT_TRUE(encoder1.release_started.Wait(TimeDelta::Seconds(5)));
  EXPECT_TRUE(encoder2.release_started.Wait(TimeDelta::Seconds(5)));

  // Unblock stream2's retired queue BEFORE stream1's while `~Call()` is
  // waiting; `~Call()` must stay blocked until both queues finish draining.
  Event destroying_call;
  std::unique_ptr<TaskQueueBase, TaskQueueDeleter> unblock_queue =
      env_.task_queue_factory().CreateTaskQueue(
          "UnblockReleases", TaskQueueFactory::Priority::kNormal);
  unblock_queue->PostTask([&] {
    EXPECT_TRUE(destroying_call.Wait(TimeDelta::Seconds(5)));
    encoder2.unblock_release.Set();
    EXPECT_TRUE(encoder2.destroyed.Wait(TimeDelta::Seconds(5)));
    encoder1.unblock_release.Set();
  });

  destroying_call.Set();
  call_.reset();

  EXPECT_TRUE(encoder1.destroyed.Wait(TimeDelta::Zero()));
  EXPECT_TRUE(encoder2.destroyed.Wait(TimeDelta::Zero()));
  unblock_queue.reset();
  main_loop_.Flush();
}

TEST_F(CallAsyncStopTest,
       RecreatingVideoSendStreamDefersNewEncoderUntilPreviousReleases) {
  EncoderEvents encoder1;
  Event encoder2_init_done(/*manual_reset=*/true, /*initially_signaled=*/false);
  Event deferred_frame_destroyed;
  Event post_drain_frame_processed;
  std::atomic<int> created_count{0};
  std::atomic<bool> encoder1_destroyed_before_encoder2_created{false};

  FunctionVideoEncoderFactory encoder_factory(
      [&](const Environment& encoder_env, const SdpVideoFormat& /*format*/) {
        if (++created_count == 1) {
          return std::make_unique<test::BlockingReleaseVideoEncoder>(
              encoder_env, encoder1.AsBlockingEvents());
        }
        encoder1_destroyed_before_encoder2_created.store(
            encoder1.destroyed.Wait(TimeDelta::Zero()));
        main_loop_.PostTask([&] { main_loop_.Quit(); });
        return std::make_unique<test::BlockingReleaseVideoEncoder>(
            encoder_env, test::BlockingReleaseVideoEncoder::Events{
                             .init_done = &encoder2_init_done});
      });

  StartedStream started1 =
      StartStreamAndWaitForInit(&encoder_factory, &encoder1.init_done);
  EXPECT_EQ(created_count.load(), 1);

  // Destroy `stream1` while its `Release()` blocks, and immediately create
  // `stream2` and feed it a frame.
  DestroyStreamNonBlocking(started1.stream, &encoder1.unblock_release);
  EXPECT_TRUE(encoder1.release_started.Wait(TimeDelta::Seconds(5)));

  class RefreshFrameForwarder : public test::FrameForwarder {
   public:
    explicit RefreshFrameForwarder(Event* post_drain_frame_processed)
        : post_drain_frame_processed_(post_drain_frame_processed) {}

    void RequestRefreshFrame() override {
      ++refresh_requests_;
      IncomingCapturedFrame(test::CreateBlackVideoFrameWithDestructionEvent(
          320, 240, 1066, post_drain_frame_processed_));
    }

    int refresh_requests() const { return refresh_requests_; }

   private:
    Event* const post_drain_frame_processed_;
    int refresh_requests_ = 0;
  };

  VideoSendStream* stream2 = CreateStream(&encoder_factory);
  RefreshFrameForwarder source2(&post_drain_frame_processed);
  stream2->SetSource(&source2, DegradationPreference::MAINTAIN_FRAMERATE);
  stream2->Start();
  // `stream2`'s SetSource() is deferred while `encoder1` is still releasing, so
  // `source2` has no sinks yet and this frame is dropped without creating
  // `encoder2`.
  source2.IncomingCapturedFrame(test::CreateBlackVideoFrameWithDestructionEvent(
      320, 240, 1033, &deferred_frame_destroyed));
  main_loop_.Flush();

  // `encoder2` must NOT be created while `encoder1` is still releasing.
  EXPECT_FALSE(source2.has_sinks());
  EXPECT_TRUE(deferred_frame_destroyed.Wait(TimeDelta::Zero()));
  EXPECT_EQ(source2.refresh_requests(), 0);
  EXPECT_EQ(created_count.load(), 1);
  EXPECT_FALSE(encoder2_init_done.Wait(TimeDelta::Zero()));

  // Unblock `encoder1`; once `main_loop_` processes the drain notification,
  // `stream2` attaches `source2` and requests a refresh frame, which creates &
  // initializes `encoder2` strictly after `encoder1` has been destroyed.
  encoder1.unblock_release.Set();
  main_loop_.RunFor(TimeDelta::Seconds(5));
  EXPECT_TRUE(encoder1.destroyed.Wait(TimeDelta::Zero()));
  EXPECT_TRUE(source2.has_sinks());
  EXPECT_EQ(source2.refresh_requests(), 1);
  EXPECT_TRUE(encoder2_init_done.Wait(TimeDelta::Seconds(5)));
  EXPECT_TRUE(post_drain_frame_processed.Wait(TimeDelta::Seconds(5)));
  EXPECT_EQ(created_count.load(), 2);
  EXPECT_TRUE(encoder1_destroyed_before_encoder2_created.load());

  call_->DestroyVideoSendStream(stream2);
  ResetCall();
}

TEST_F(CallAsyncStopTest,
       DestroyingDeferredVideoSendStreamBeforeDrainDoesNotCreateEncoder) {
  EncoderEvents encoder1;
  Event factory_destroyed(/*manual_reset=*/true, /*initially_signaled=*/false);
  bool encoder_destroyed_before_factory = false;
  std::atomic<int> created_count{0};
  auto encoder_factory = std::make_unique<DestroyTrackingEncoderFactory>(
      std::make_unique<FunctionVideoEncoderFactory>(
          [&](const Environment& encoder_env,
              const SdpVideoFormat& /*format*/) {
            ++created_count;
            return std::make_unique<test::BlockingReleaseVideoEncoder>(
                encoder_env, encoder1.AsBlockingEvents());
          }),
      &encoder1.destroyed, &factory_destroyed,
      &encoder_destroyed_before_factory, &main_loop_);
  VideoEncoderFactory* raw_factory = encoder_factory.get();

  StartedStream started1 =
      StartStreamAndWaitForInit(raw_factory, &encoder1.init_done);
  EXPECT_EQ(created_count.load(), 1);

  DestroyStreamNonBlocking(started1.stream, &encoder1.unblock_release);
  EXPECT_TRUE(encoder1.release_started.Wait(TimeDelta::Seconds(5)));

  // Create `stream2` while `encoder1` is blocked in Release(), feed it a frame,
  // then destroy `stream2` before `encoder1` finishes releasing. Passing
  // `encoder_factory` as keep-alive lets `main_loop_` quit once both retired
  // queues have drained and `OnEncoderQueuesDrained()` has run.
  VideoSendStream* stream2 = CreateStream(raw_factory);
  test::FrameForwarder source2;
  stream2->SetSource(&source2, DegradationPreference::MAINTAIN_FRAMERATE);
  stream2->Start();
  source2.IncomingCapturedFrame(test::CreateBlackVideoFrame(320, 240, 1033));

  call_->DestroyVideoSendStreamWithKeepAlive(stream2,
                                             std::move(encoder_factory));

  encoder1.unblock_release.Set();
  main_loop_.RunFor(TimeDelta::Seconds(5));
  EXPECT_TRUE(factory_destroyed.Wait(TimeDelta::Zero()));
  EXPECT_TRUE(encoder1.destroyed.Wait(TimeDelta::Zero()));

  ResetCall();
  EXPECT_EQ(created_count.load(), 1);
}

TEST_F(CallAsyncStopTest,
       OnEncoderQueuesDrainedHandlesStreamDestructionDuringCallback) {
  EncoderEvents encoder1;
  auto encoder_factory = MakeBlockingEncoderFactory(&encoder1);
  StartedStream started1 =
      StartStreamAndWaitForInit(encoder_factory.get(), &encoder1.init_done,
                                /*ssrc=*/42);

  DestroyStreamNonBlocking(started1.stream, &encoder1.unblock_release);
  EXPECT_TRUE(encoder1.release_started.Wait(TimeDelta::Seconds(5)));

  // Create two deferred streams. Whichever stream's deferred AddOrUpdateSink()
  // fires first destroys the peer stream re-entrantly while
  // Call::OnEncoderQueuesDrained() is iterating its snapshot.
  VideoSendStream* stream2 = CreateStream(encoder_factory.get(), /*ssrc=*/43);
  VideoSendStream* stream3 = CreateStream(encoder_factory.get(), /*ssrc=*/44);
  VideoSendStream* destroyed_stream = nullptr;

  class ReentrantDestroyingSource : public test::FrameForwarder {
   public:
    ReentrantDestroyingSource(Call* call,
                              RunLoop* main_loop,
                              VideoSendStream* peer_stream,
                              VideoSendStream** destroyed_stream)
        : call_(call),
          main_loop_(main_loop),
          peer_stream_(peer_stream),
          destroyed_stream_(destroyed_stream) {}

    void AddOrUpdateSink(VideoSinkInterface<VideoFrame>* sink,
                         const VideoSinkWants& wants) override {
      test::FrameForwarder::AddOrUpdateSink(sink, wants);
      if (*destroyed_stream_ == nullptr) {
        *destroyed_stream_ = peer_stream_;
        call_->DestroyVideoSendStream(peer_stream_);
        main_loop_->Quit();
      }
    }

   private:
    Call* const call_;
    RunLoop* const main_loop_;
    VideoSendStream* const peer_stream_;
    VideoSendStream** const destroyed_stream_;
  };

  ReentrantDestroyingSource source2(call_.get(), &main_loop_, stream3,
                                    &destroyed_stream);
  ReentrantDestroyingSource source3(call_.get(), &main_loop_, stream2,
                                    &destroyed_stream);
  stream2->SetSource(&source2, DegradationPreference::MAINTAIN_FRAMERATE);
  stream3->SetSource(&source3, DegradationPreference::MAINTAIN_FRAMERATE);

  encoder1.unblock_release.Set();
  main_loop_.RunFor(TimeDelta::Seconds(5));
  EXPECT_NE(destroyed_stream, nullptr);
  if (destroyed_stream != nullptr) {
    const test::FrameForwarder& surviving_source =
        (destroyed_stream == stream3) ? source2 : source3;
    const test::FrameForwarder& destroyed_source =
        (destroyed_stream == stream3) ? source3 : source2;
    EXPECT_TRUE(surviving_source.has_sinks());
    EXPECT_FALSE(destroyed_source.has_sinks());
  }

  if (destroyed_stream != stream2) {
    call_->DestroyVideoSendStream(stream2);
  }
  if (destroyed_stream != stream3) {
    call_->DestroyVideoSendStream(stream3);
  }
  ResetCall();
}

}  // namespace webrtc
