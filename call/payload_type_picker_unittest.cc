/*
 *  Copyright 2024 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "call/payload_type_picker.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "api/payload_type.h"
#include "api/rtc_error.h"
#include "api/rtp_header_extension_id.h"
#include "api/video_codecs/sdp_video_format.h"
#include "call/payload_type.h"
#include "media/base/codec.h"
#include "media/base/media_constants.h"
#include "test/create_test_environment.h"
#include "test/gmock.h"
#include "test/gtest.h"

namespace webrtc {

using testing::Contains;
using testing::Eq;
using testing::Ge;
using testing::IsEmpty;
using testing::Le;
using testing::Ne;
using testing::Not;
using testing::UnorderedElementsAre;

TEST(PayloadTypePicker, PayloadTypeAssignmentWorks) {
  // Note: This behavior is due to be deprecated and removed.
  PayloadType pt_a(1);
  PayloadType pt_b = 1;  // Implicit conversion
  EXPECT_EQ(pt_a, pt_b);
  int pt_as_int = pt_a;  // Implicit conversion
  EXPECT_EQ(1, pt_as_int);
}

TEST(PayloadTypePicker, InstantiateTypes) {
  PayloadTypePicker picker;
  PayloadTypeRecorder recorder(picker);
}

TEST(PayloadTypePicker, StoreAndRecall) {
  PayloadTypePicker picker;
  PayloadTypeRecorder recorder(picker);
  const PayloadType a_payload_type(123);
  const PayloadType not_a_payload_type(44);
  Codec a_codec = CreateVideoCodec(0, "vp8");
  auto error = recorder.AddMapping(a_payload_type, a_codec);
  ASSERT_TRUE(error.ok());
  auto result = recorder.LookupCodec(a_payload_type);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result.value(), a_codec);
  auto result_pt = recorder.LookupPayloadType(a_codec);
  ASSERT_TRUE(result_pt.ok());
  EXPECT_EQ(result_pt.value(), a_payload_type);
  EXPECT_FALSE(recorder.LookupCodec(not_a_payload_type).ok());
}

TEST(PayloadTypePicker, ModifyingPtIsIgnored) {
  // Arguably a spec violation, but happens in production.
  // To be decided: Whether we should disallow codec change, fmtp change
  // or both.
  PayloadTypePicker picker;
  PayloadTypeRecorder recorder(picker);
  const PayloadType a_payload_type(123);
  Codec a_codec = CreateVideoCodec(Codec::kIdNotSet, "vp8");
  Codec b_codec = CreateVideoCodec(Codec::kIdNotSet, "vp9");
  recorder.AddMapping(a_payload_type, a_codec);
  auto error = recorder.AddMapping(a_payload_type, b_codec);
  EXPECT_TRUE(error.ok());
  auto result = recorder.LookupCodec(a_payload_type);
  // Redefinition should be accepted.
  EXPECT_EQ(result.value(), b_codec);
}

TEST(PayloadTypePicker, ModifyingPtIsAnErrorIfDisallowed) {
  PayloadTypePicker picker;
  PayloadTypeRecorder recorder(picker);
  const PayloadType a_payload_type(123);
  Codec a_codec = CreateVideoCodec(Codec::kIdNotSet, "vp8");
  Codec b_codec = CreateVideoCodec(Codec::kIdNotSet, "vp9");
  recorder.DisallowRedefinition();
  recorder.AddMapping(a_payload_type, a_codec);
  auto error = recorder.AddMapping(a_payload_type, b_codec);
  EXPECT_FALSE(error.ok());
  auto result = recorder.LookupCodec(a_payload_type);
  // Attempted redefinition should be ignored.
  EXPECT_EQ(result.value(), a_codec);
  recorder.ReallowRedefinition();
}

TEST(PayloadTypePicker, StaticValueIsGood) {
  PayloadTypePicker picker;
  Codec a_codec = CreateAudioCodec(-1, kPcmuCodecName, 8000, 1);
  auto result = picker.SuggestMapping(a_codec);
  // In the absence of existing mappings, PCMU always has 0 as PT.
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result.value(), PayloadType(0));
}

TEST(PayloadTypePicker, DynamicValueIsGood) {
  PayloadTypePicker picker;
  Codec a_codec = CreateAudioCodec(-1, "lyra", 8000, 1);
  auto result = picker.SuggestMapping(a_codec);
  // This should result in a value from the dynamic range; since this is the
  // first assignment, it should be in the upper range.
  ASSERT_TRUE(result.ok());
  EXPECT_GE(result.value(), PayloadType(96));
  EXPECT_LE(result.value(), PayloadType(127));
}

TEST(PayloadTypePicker, RecordedValueReturned) {
  PayloadTypePicker picker;
  PayloadTypeRecorder recorder(picker);
  Codec a_codec = CreateAudioCodec(-1, "lyra", 8000, 1);
  recorder.AddMapping(47, a_codec);
  auto result = picker.SuggestMapping(a_codec);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(47, result.value());
}

TEST(PayloadTypePicker, RecordedValueExcluded) {
  PayloadTypePicker picker;
  PayloadTypeRecorder recorder1(picker);
  PayloadTypeRecorder recorder2(picker);
  Codec a_codec = CreateAudioCodec(-1, "lyra", 8000, 1);
  Codec b_codec = CreateAudioCodec(-1, "mlcodec", 8000, 1);
  recorder1.AddMapping(47, a_codec);
  recorder2.AddMapping(47, b_codec);
  auto result = picker.SuggestMapping(b_codec);
  ASSERT_TRUE(result.ok());
  EXPECT_NE(47, result.value());
}

TEST(PayloadTypePicker, PayloadTypesAreReleasedWithTheirRecorder) {
  PayloadTypePicker picker;
  Codec a_codec = CreateAudioCodec(-1, "lyra", 8000, 1);
  PayloadType payload_type = PayloadType::NotSet();
  {
    PayloadTypeRecorder recorder(picker);
    payload_type = picker.SuggestMapping(a_codec).value();
    ASSERT_TRUE(recorder.AddMapping(payload_type, a_codec).ok());
    picker.ReleaseUnusedPayloadTypes();
    EXPECT_TRUE(picker.IsSeen(payload_type));
  }
  picker.ReleaseUnusedPayloadTypes();
  EXPECT_FALSE(picker.IsSeen(payload_type));
}

TEST(PayloadTypePicker, RetainOnlyReleasesUnusedPayloadTypes) {
  PayloadTypePicker picker;
  PayloadTypeRecorder recorder(picker);
  const PayloadType kept(96);
  const PayloadType dropped(97);
  ASSERT_TRUE(recorder.AddMapping(kept, CreateVideoCodec(96, "vp8")).ok());
  ASSERT_TRUE(recorder.AddMapping(dropped, CreateVideoCodec(97, "vp9")).ok());
  recorder.RetainOnly({kept});
  picker.ReleaseUnusedPayloadTypes();
  EXPECT_TRUE(picker.IsSeen(kept));
  EXPECT_FALSE(picker.IsSeen(dropped));
  EXPECT_TRUE(recorder.LookupCodec(kept).ok());
  EXPECT_FALSE(recorder.LookupCodec(dropped).ok());
}

TEST(PayloadTypePicker, ReleasedPayloadTypesAreHandedOutAgain) {
  PayloadTypePicker picker;
  Codec a_codec = CreateAudioCodec(-1, "lyra", 8000, 1);
  Codec b_codec = CreateAudioCodec(-1, "mlcodec", 8000, 1);
  PayloadType a_payload_type = picker.SuggestMapping(a_codec).value();
  picker.ReleaseUnusedPayloadTypes();
  EXPECT_EQ(picker.SuggestMapping(b_codec).value(), a_payload_type);
}

TEST(PayloadTypePicker, ReleasedPayloadTypeReassignedDoesNotCollideOnReuse) {
  PayloadTypePicker picker;
  Codec a_codec = CreateAudioCodec(-1, "lyra", 8000, 1);
  Codec b_codec = CreateAudioCodec(-1, "mlcodec", 8000, 1);
  PayloadType a_pt = PayloadType::NotSet();
  {
    PayloadTypeRecorder recorder1(picker);
    a_pt = picker.SuggestMapping(a_codec).value();
    ASSERT_TRUE(recorder1.AddMapping(a_pt, a_codec).ok());
  }
  picker.ReleaseUnusedPayloadTypes();

  PayloadTypeRecorder recorder2(picker);
  PayloadType b_pt = picker.SuggestMapping(b_codec).value();
  ASSERT_TRUE(recorder2.AddMapping(b_pt, b_codec).ok());
  EXPECT_EQ(b_pt, a_pt);

  PayloadType a_new_pt = picker.SuggestMapping(a_codec).value();
  EXPECT_NE(a_new_pt, b_pt);
}

TEST(PayloadTypePicker, ReleasedPayloadTypeReassignedUpdatesMappingTable) {
  PayloadTypePicker picker;
  Codec a_codec = CreateAudioCodec(-1, "lyra", 8000, 1);
  Codec b_codec = CreateAudioCodec(-1, "mlcodec", 8000, 1);
  PayloadType a_pt = picker.SuggestMapping(a_codec).value();
  EXPECT_EQ(picker.LookupCodec(a_pt), a_codec);

  picker.ReleaseUnusedPayloadTypes();

  PayloadType b_pt = picker.SuggestMapping(b_codec).value();
  EXPECT_EQ(b_pt, a_pt);
  EXPECT_EQ(picker.LookupCodec(b_pt), b_codec);

  // Stringification should only contain the updated mapping for this payload
  // type, not a stale entry for a_codec.
  std::string stringified = absl::StrCat(picker);
  EXPECT_THAT(stringified,
              testing::HasSubstr(absl::StrCat("\n ", b_pt, ":", b_codec)));
  EXPECT_THAT(stringified, testing::Not(testing::HasSubstr(
                               absl::StrCat("\n ", a_pt, ":", a_codec))));
}

TEST(PayloadTypePicker, DefaultPayloadTypesStayReserved) {
  PayloadTypePicker picker;
  picker.ReleaseUnusedPayloadTypes();
  // 111 is the payload type that opus is customarily given.
  EXPECT_TRUE(picker.IsSeen(PayloadType(111)));
}

namespace {

// Reserves every dynamic payload type of `picker` that is not reserved yet and
// returns the ones that were reserved before, i.e. the default ones.
std::vector<PayloadType> ReserveAllButDefaultPayloadTypes(
    PayloadTypePicker& picker) {
  std::vector<PayloadType> defaults;
  int filler = 0;
  for (auto [first, last] : {std::pair{35, 63}, std::pair{96, 127}}) {
    for (int pt = first; pt <= last; ++pt) {
      if (picker.IsSeen(PayloadType(pt))) {
        defaults.push_back(PayloadType(pt));
      } else {
        picker.AddMapping(
            PayloadType(pt),
            CreateVideoCodec(pt, absl::StrCat("filler", filler++)));
      }
    }
  }
  return defaults;
}

}  // namespace

// The default payload types of CN at 16 and 32 kHz and of telephone-event at
// 16 and 32 kHz, which WebRTC never generates.
const PayloadType kReusableDefaultPayloadTypes[] = {
    PayloadType(105), PayloadType(106), PayloadType(112), PayloadType(113)};

TEST(PayloadTypePicker, IdleDefaultPayloadTypeIsUsedWhenNoOtherIsLeft) {
  PayloadTypePicker picker;
  std::vector<PayloadType> defaults = ReserveAllButDefaultPayloadTypes(picker);
  ASSERT_THAT(defaults, Not(IsEmpty()));

  RTCErrorOr<PayloadType> pt = picker.SuggestMapping(CreateVideoCodec("vp8"));
  ASSERT_TRUE(pt.ok()) << pt.error().message();
  EXPECT_THAT(kReusableDefaultPayloadTypes, Contains(pt.value()));
}

TEST(PayloadTypePicker, IdleDefaultPayloadTypeIsHandedOutOnce) {
  PayloadTypePicker picker;
  ReserveAllButDefaultPayloadTypes(picker);

  RTCErrorOr<PayloadType> vp8_pt =
      picker.SuggestMapping(CreateVideoCodec("vp8"));
  RTCErrorOr<PayloadType> vp9_pt =
      picker.SuggestMapping(CreateVideoCodec("vp9"));
  ASSERT_TRUE(vp8_pt.ok()) << vp8_pt.error().message();
  ASSERT_TRUE(vp9_pt.ok()) << vp9_pt.error().message();
  EXPECT_THAT(vp8_pt.value(), Ne(vp9_pt.value()));
}

TEST(PayloadTypePicker, OnlyReusableDefaultPayloadTypesAreUsed) {
  PayloadTypePicker picker;
  ReserveAllButDefaultPayloadTypes(picker);

  // The payload types of opus, RED and telephone-event at 8 and 48 kHz stay
  // reserved although nothing maps them, e.g. while the video section of an
  // offer is built before the audio section.
  for (int i = 0; i < 4; ++i) {
    RTCErrorOr<PayloadType> pt =
        picker.SuggestMapping(CreateVideoCodec(absl::StrCat("codec", i)));
    ASSERT_TRUE(pt.ok()) << pt.error().message();
    EXPECT_THAT(kReusableDefaultPayloadTypes, Contains(pt.value()));
  }
  RTCErrorOr<PayloadType> pt = picker.SuggestMapping(CreateVideoCodec("vp8"));
  ASSERT_FALSE(pt.ok());
  EXPECT_THAT(pt.error().type(), Eq(RTCErrorType::RESOURCE_EXHAUSTED));
}

TEST(PayloadTypePicker, OnlyIdleDefaultPayloadTypesAreUsed) {
  PayloadTypePicker picker;
  PayloadTypeRecorder recorder(picker);
  ReserveAllButDefaultPayloadTypes(picker);
  // Map all reusable default payload types but the last one.
  for (PayloadType pt :
       {PayloadType(105), PayloadType(106), PayloadType(112)}) {
    std::optional<Codec> codec = picker.LookupCodec(pt);
    ASSERT_TRUE(codec.has_value());
    ASSERT_TRUE(recorder.AddMapping(pt, *codec).ok());
  }

  RTCErrorOr<PayloadType> vp8_pt =
      picker.SuggestMapping(CreateVideoCodec("vp8"));
  ASSERT_TRUE(vp8_pt.ok()) << vp8_pt.error().message();
  EXPECT_THAT(vp8_pt.value(), Eq(PayloadType(113)));
  ASSERT_TRUE(
      recorder.AddMapping(vp8_pt.value(), CreateVideoCodec("vp8")).ok());

  RTCErrorOr<PayloadType> vp9_pt =
      picker.SuggestMapping(CreateVideoCodec("vp9"));
  ASSERT_FALSE(vp9_pt.ok());
  EXPECT_THAT(vp9_pt.error().type(), Eq(RTCErrorType::RESOURCE_EXHAUSTED));
}

TEST(PayloadTypePicker, ClaimedDefaultPayloadTypeIsNotUsedWithoutRecorder) {
  PayloadTypePicker picker;
  // Claim 105 through its default mapping and 106 directly.
  RTCErrorOr<PayloadType> cn_pt =
      picker.SuggestMapping(CreateAudioCodec(-1, kCnCodecName, 16000, 1));
  ASSERT_TRUE(cn_pt.ok()) << cn_pt.error().message();
  ASSERT_THAT(cn_pt.value(), Eq(PayloadType(105)));
  ASSERT_TRUE(
      picker.AddMapping(PayloadType(106), CreateAudioCodec(-1, "lyra", 8000, 1))
          .ok());
  ReserveAllButDefaultPayloadTypes(picker);

  RTCErrorOr<PayloadType> vp8_pt =
      picker.SuggestMapping(CreateVideoCodec("vp8"));
  RTCErrorOr<PayloadType> vp9_pt =
      picker.SuggestMapping(CreateVideoCodec("vp9"));
  ASSERT_TRUE(vp8_pt.ok()) << vp8_pt.error().message();
  ASSERT_TRUE(vp9_pt.ok()) << vp9_pt.error().message();
  EXPECT_THAT((std::vector{vp8_pt.value(), vp9_pt.value()}),
              UnorderedElementsAre(PayloadType(112), PayloadType(113)));
  RTCErrorOr<PayloadType> av1_pt =
      picker.SuggestMapping(CreateVideoCodec("av1"));
  ASSERT_FALSE(av1_pt.ok());
  EXPECT_THAT(av1_pt.error().type(), Eq(RTCErrorType::RESOURCE_EXHAUSTED));
}

TEST(PayloadTypePicker, UsedDefaultPayloadTypeIsReservedAgainWhenReleased) {
  PayloadTypePicker picker;
  ReserveAllButDefaultPayloadTypes(picker);
  RTCErrorOr<PayloadType> pt = picker.SuggestMapping(CreateVideoCodec("vp8"));
  ASSERT_TRUE(pt.ok()) << pt.error().message();

  // No recorder maps the payload type. It is released, but it is a default
  // payload type, so it stays reserved.
  picker.ReleaseUnusedPayloadTypes();
  EXPECT_TRUE(picker.IsSeen(pt.value()));
  EXPECT_FALSE(picker.IsSeen(PayloadType(96)));
}

TEST(PayloadTypePicker, AudioGetsHigherRange) {
  PayloadTypePicker picker;
  Codec an_audio_codec = CreateAudioCodec(-1, "lyra", 8000, 1);
  auto result = picker.SuggestMapping(an_audio_codec).value();
  EXPECT_THAT(result, Ge(96));
}

TEST(PayloadTypePicker, AudioRedGetsLowerRange) {
  PayloadTypePicker picker;
  Codec an_audio_codec = CreateAudioCodec(-1, "red", 48000, 2);
  auto result = picker.SuggestMapping(an_audio_codec).value();
  EXPECT_THAT(result, Le(63));
}

TEST(PayloadTypePicker, VideoGetsTreatedSpecially) {
  PayloadTypePicker picker;
  Codec h264_constrained = CreateVideoCodec(
      SdpVideoFormat(kH264CodecName, {{kH264FmtpProfileLevelId, "42e01f"},
                                      {kH264FmtpLevelAsymmetryAllowed, "1"},
                                      {kH264FmtpPacketizationMode, "1"}}));
  Codec h264_yuv444 = CreateVideoCodec(
      SdpVideoFormat(kH264CodecName, {{kH264FmtpProfileLevelId, "f4001f"},
                                      {kH264FmtpLevelAsymmetryAllowed, "1"},
                                      {kH264FmtpPacketizationMode, "1"}}));
  Codec vp9_profile_2 =
      CreateVideoCodec({kVp9CodecName, {{kVP9ProfileId, "2"}}});
  Codec vp9_profile_3 =
      CreateVideoCodec({kVp9CodecName, {{kVP9ProfileId, "3"}}});
  Codec h265 = CreateVideoCodec(
      SdpVideoFormat(kH265CodecName, {{kH265FmtpProfileId, "1"},
                                      {kH265FmtpTierFlag, "0"},
                                      {kH265FmtpLevelId, "93"},
                                      {kH265FmtpTxMode, "SRST"}}));
  // Valid for high range only.
  EXPECT_THAT(picker.SuggestMapping(h264_constrained).value(), Ge(96));
  EXPECT_THAT(picker.SuggestMapping(vp9_profile_2).value(), Ge(96));
  // Valid for lower range.
  EXPECT_THAT(picker.SuggestMapping(h264_yuv444).value(), Le(63));
  EXPECT_THAT(picker.SuggestMapping(vp9_profile_3).value(), Le(63));
  EXPECT_THAT(picker.SuggestMapping(h265).value(), Le(63));

  // RTX with a primary codec in the lower range is valid for lower range.
  Codec lower_range_rtx = CreateVideoRtxCodec(Codec::kIdNotSet, 63);
  EXPECT_THAT(picker.SuggestMapping(lower_range_rtx).value(), Le(63));
}

TEST(PayloadTypePicker, ChoosingH264Profiles) {
  // No opinion on whether these are right or wrong, just that their
  // behavior is consistent.
  PayloadTypePicker picker;
  Codec h264_constrained = CreateVideoCodec(
      SdpVideoFormat(kH264CodecName, {{kH264FmtpProfileLevelId, "42e01f"},
                                      {kH264FmtpLevelAsymmetryAllowed, "1"},
                                      {kH264FmtpPacketizationMode, "1"}}));
  Codec h264_high_1f = CreateVideoCodec(
      SdpVideoFormat(kH264CodecName, {{kH264FmtpProfileLevelId, "640c1f"},
                                      {kH264FmtpLevelAsymmetryAllowed, "1"},
                                      {kH264FmtpPacketizationMode, "1"}}));
  Codec h264_high_2a = CreateVideoCodec(
      SdpVideoFormat(kH264CodecName, {{kH264FmtpProfileLevelId, "640c2a"},
                                      {kH264FmtpLevelAsymmetryAllowed, "1"},
                                      {kH264FmtpPacketizationMode, "1"}}));
  PayloadType pt_constrained = picker.SuggestMapping(h264_constrained).value();
  PayloadType pt_high_1f = picker.SuggestMapping(h264_high_1f).value();
  PayloadType pt_high_2a = picker.SuggestMapping(h264_high_2a).value();
  EXPECT_THAT(pt_constrained, Ne(pt_high_1f));
  EXPECT_THAT(pt_high_1f, Eq(pt_high_2a));
}

TEST(PayloadTypePicker, AbslStringify) {
  PayloadTypePicker picker;
  Codec a_codec = CreateAudioCodec(-1, "lyra", 8000, 1);
  Codec b_codec = CreateVideoCodec(-1, "vp8");

  picker.AddMapping(47, a_codec);
  picker.AddMapping(100, b_codec);

  std::string s = absl::StrCat(picker);

  EXPECT_THAT(s, testing::HasSubstr("Reserved:"));
  EXPECT_THAT(s, testing::HasSubstr(" 47"));
  EXPECT_THAT(s, testing::HasSubstr(" 100"));
  EXPECT_THAT(s, testing::HasSubstr("Entries:"));
  EXPECT_THAT(s, testing::HasSubstr("\n 47:[-1:audio/lyra/8000/1]"));
  EXPECT_THAT(s, testing::HasSubstr("\n 100:[-1:video/vp8/90000/0]"));
}

TEST(RtpHeaderExtensionRecorder, StoreAndRecall) {
  RtpHeaderExtensionRecorder recorder(CreateTestEnvironment());
  RTCError error = recorder.AddMapping(RtpHeaderExtensionId(1), "uri", false);
  EXPECT_TRUE(error.ok());
  RTCErrorOr<RtpHeaderExtensionId> result = recorder.LookupId("uri", false);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result.value(), RtpHeaderExtensionId(1));
}

TEST(RtpHeaderExtensionRecorder, RedefinitionReturnsOkByDefault) {
  RtpHeaderExtensionRecorder recorder(CreateTestEnvironment());
  recorder.AddMapping(RtpHeaderExtensionId(1), "uri", false);
  RTCError error = recorder.AddMapping(RtpHeaderExtensionId(2), "uri", false);
  EXPECT_TRUE(error.ok());
  EXPECT_EQ(recorder.LookupId("uri", false).value(), RtpHeaderExtensionId(2));
}

TEST(RtpHeaderExtensionRecorder, RedefinitionReturnsErrorWithFieldTrial) {
  RtpHeaderExtensionRecorder recorder(CreateTestEnvironment(
      {.field_trials = "WebRTC-ErrorOnRtpExtensionRedefinition/Enabled/"}));
  recorder.AddMapping(RtpHeaderExtensionId(1), "uri", false);
  RTCError error = recorder.AddMapping(RtpHeaderExtensionId(2), "uri", false);
  EXPECT_FALSE(error.ok());
  EXPECT_EQ(recorder.LookupId("uri", false).value(), RtpHeaderExtensionId(1));
}

}  // namespace webrtc
