/*
 *  Copyright 2025 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

// This file contains tests that verify the correct working of switching
// to a different callee between PR-Answer and Answer.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "api/data_channel_interface.h"
#include "api/dtls_transport_interface.h"
#include "api/jsep.h"
#include "api/peer_connection_interface.h"
#include "api/rtc_error.h"
#include "api/test/rtc_error_matchers.h"
#include "p2p/base/connection_info.h"
#include "p2p/base/transport_description.h"
#include "p2p/base/transport_info.h"
#include "p2p/test/test_turn_server.h"
#include "pc/peer_connection.h"
#include "pc/test/fake_rtc_certificate_generator.h"
#include "pc/test/integration_test_helpers.h"
#include "rtc_base/socket_address.h"
#include "rtc_base/task_queue_for_test.h"
#include "test/gmock.h"
#include "test/gtest.h"
#include "test/wait_until.h"

namespace webrtc {

using ::testing::Eq;
using ::testing::Field;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsTrue;
using ::testing::Ne;
using ::testing::Not;

class PeerConnectionPrAnswerSwitchTest
    : public PeerConnectionIntegrationBaseTest {
 public:
  PeerConnectionPrAnswerSwitchTest()
      : PeerConnectionIntegrationBaseTest(SdpSemantics::kUnifiedPlan) {}
  std::unique_ptr<PeerConnectionIntegrationWrapper> SetupCallee2(
      bool addTurn,
      bool create_media_engine) {
    RTCConfiguration config;
    if (addTurn) {
      static const SocketAddress turn_server_1_internal_address{"192.0.2.1",
                                                                3478};
      static const SocketAddress turn_server_1_external_address{"192.0.3.1", 0};
      TestTurnServer* turn_server_1 = CreateTurnServer(
          turn_server_1_internal_address, turn_server_1_external_address);

      // Bypass permission check on received packets so media can be sent before
      // the candidate is signaled.
      SendTask(network_thread(), [turn_server_1] {
        turn_server_1->set_enable_permission_checks(false);
      });

      PeerConnectionInterface::IceServer ice_server_1;
      ice_server_1.urls.push_back("turn:192.0.2.1:3478");
      ice_server_1.username = "test";
      ice_server_1.password = "test";
      config.servers.push_back(ice_server_1);
      config.type = PeerConnectionInterface::kRelay;
      config.presume_writable_when_fully_relayed = true;
    }
    CreatePeerConnectionWrappersWithConfig(config, config, create_media_engine);
    PeerConnectionDependencies dependencies(nullptr);
    // Ensure that the key of callee2 is different from the key of
    // callee1, so that reconnection will trigger an ICE restart.
    std::unique_ptr<FakeRTCCertificateGenerator> cert_generator(
        new FakeRTCCertificateGenerator());
    cert_generator->use_alternate_key();
    dependencies.cert_generator = std::move(cert_generator);
    auto callee2 = CreatePeerConnectionWrapper(
        "Callee2", nullptr, &config, std::move(dependencies), nullptr,
        /*reset_encoder_factory=*/false,
        /*reset_decoder_factory=*/false, create_media_engine);
    ConnectFakeSignaling();
    callee2->set_signaling_message_receiver(caller());
    return callee2;
  }

#ifdef WEBRTC_HAVE_SCTP
  std::unique_ptr<PeerConnectionIntegrationWrapper> SetupCallee2AndDc(
      bool addTurn) {
    std::unique_ptr<PeerConnectionIntegrationWrapper> callee2 =
        SetupCallee2(addTurn, /* create_media_engine= */ false);
    DataChannelInit dc_init;
    dc_init.negotiated = true;
    dc_init.id = 77;
    caller()->CreateDataChannel("label", &dc_init);
    callee()->CreateDataChannel("label", &dc_init);
    callee2->CreateDataChannel("label", &dc_init);

    return callee2;
  }
#endif  // WEBRTC_HAVE_SCTP

  void WaitConnected(bool prAnswer,
                     PeerConnectionIntegrationWrapper* caller,
                     PeerConnectionIntegrationWrapper* callee) {
    if (prAnswer) {
      EXPECT_EQ(caller->pc()->signaling_state(),
                PeerConnectionInterface::kHaveRemotePrAnswer);
      EXPECT_EQ(callee->pc()->signaling_state(),
                PeerConnectionInterface::kHaveLocalPrAnswer);
    } else {
      EXPECT_EQ(caller->pc()->signaling_state(),
                PeerConnectionInterface::kStable);
      EXPECT_EQ(callee->pc()->signaling_state(),
                PeerConnectionInterface::kStable);
    }
    ASSERT_THAT(
        WaitUntil([&] { return caller->pc()->peer_connection_state(); },
                  Eq(PeerConnectionInterface::PeerConnectionState::kConnected)),
        IsRtcOk());
    ASSERT_THAT(
        WaitUntil([&] { return callee->pc()->peer_connection_state(); },
                  Eq(PeerConnectionInterface::PeerConnectionState::kConnected)),
        IsRtcOk());
  }

#ifdef WEBRTC_HAVE_SCTP
  void WaitConnectedAndDcOpen(bool prAnswer,
                              PeerConnectionIntegrationWrapper* caller,
                              PeerConnectionIntegrationWrapper* callee) {
    WaitConnected(prAnswer, caller, callee);
    ASSERT_THAT(WaitUntil([&] { return caller->data_channel()->state(); },
                          Eq(DataChannelInterface::kOpen)),
                IsRtcOk());
    ASSERT_THAT(WaitUntil([&] { return callee->data_channel()->state(); },
                          Eq(DataChannelInterface::kOpen)),
                IsRtcOk());
  }

  static void SendOnDatachannelWhenConnectedCallback(
      PeerConnectionIntegrationWrapper* peer,
      const std::string& data,
      std::atomic<int>& signal) {
    if (peer->pc()->peer_connection_state() ==
            PeerConnectionInterface::PeerConnectionState::kConnected &&
        peer->data_channel()->state() == DataChannelInterface::kOpen) {
      peer->data_channel()->SendAsync(DataBuffer(data), [&](RTCError err) {
        signal.store(err.ok() ? 1 : -1);
      });
    }
  }
  void VerifyReceivedDcMessages(PeerConnectionIntegrationWrapper* peer,
                                const std::string& data,
                                std::atomic<int>& signal) {
    ASSERT_THAT(WaitUntil([&] { return signal.load(); }, Ne(0)), IsRtcOk());
    EXPECT_THAT(WaitUntil([&] { return peer->data_observer()->last_message(); },
                          Eq(data)),
                IsRtcOk());
  }
#endif  // WEBRTC_HAVE_SCTP
};

#ifdef WEBRTC_HAVE_SCTP
TEST_F(PeerConnectionPrAnswerSwitchTest, DtlsRestartOneCalleeAtATime) {
  // Keep these variables here to make sure they have a wider scope than the PC
  // objects that may have unfinished async operations (see
  // `SendOnDatachannelWhenConnectedCallback`) that depend on them when they
  // (the PC objects), go out of scope.
  std::atomic<int> caller_sent_on_dc(0);
  std::atomic<int> callee2_sent_on_dc(0);

  auto callee2 = SetupCallee2AndDc(/* addTurn= */ false);
  std::unique_ptr<SessionDescriptionInterface> offer;
  callee()->SetReceivedSdpMunger(
      [&](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        // Capture offer so that it can be sent to Callee2 too.
        offer = sdp->Clone();
      });
  callee()->SetGeneratedSdpMunger(
      [&](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        // Modify offer to kPrAnswer
        SetSdpType(sdp, SdpType::kPrAnswer);
      });
  caller()->CreateAndSetAndSignalOffer();
  ASSERT_FALSE(HasFailure());
  WaitConnectedAndDcOpen(/* prAnswer= */ true, caller(), callee());
  ASSERT_FALSE(HasFailure());

  caller()->set_connection_change_callback([&](auto new_state) {
    SendOnDatachannelWhenConnectedCallback(caller(), "KESO", caller_sent_on_dc);
  });
  // Install same cb on both connection_change_callback and
  // data_observer->set_state_change_callback since they can fire in any order.
  callee2->set_connection_change_callback([&](auto new_state) {
    SendOnDatachannelWhenConnectedCallback(callee2.get(), "KENT",
                                           callee2_sent_on_dc);
  });
  callee2->data_observer()->set_state_change_callback([&](auto new_state) {
    SendOnDatachannelWhenConnectedCallback(callee2.get(), "KENT",
                                           callee2_sent_on_dc);
  });

  // Now let callee2 get the offer, apply it and send the answer to caller.
  std::string offer_sdp;
  EXPECT_TRUE(offer->ToString(&offer_sdp));
  callee2->ReceiveSdpMessage(SdpType::kOffer, offer_sdp);
  WaitConnectedAndDcOpen(/* prAnswer= */ false, caller(), callee2.get());
  ASSERT_FALSE(HasFailure());

  VerifyReceivedDcMessages(caller(), "KENT", callee2_sent_on_dc);
  VerifyReceivedDcMessages(callee2.get(), "KESO", caller_sent_on_dc);
  ASSERT_FALSE(HasFailure());
}
#endif  // WEBRTC_HAVE_SCTP

TEST_F(PeerConnectionPrAnswerSwitchTest, SendMediaNoDataChannel) {
  std::unique_ptr<PeerConnectionIntegrationWrapper> second_callee =
      SetupCallee2(/* addTurn= */ false, /* create_media_engine= */ true);
  std::string saved_offer;
  caller()->AddAudioVideoTracks();
  caller()->SetGeneratedSdpMunger(
      [&](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        sdp->ToString(&saved_offer);
      });
  callee()->SetGeneratedSdpMunger(
      [](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        SetSdpType(sdp, SdpType::kPrAnswer);
      });
  caller()->CreateAndSetAndSignalOffer();
  ASSERT_TRUE(WaitUntil([&] {
    return caller()->pc()->signaling_state() ==
           PeerConnectionInterface::kHaveRemotePrAnswer;
  }));
  WaitConnected(/* prAnswer= */ true, caller(), callee());
  MediaExpectations media_expectations;
  media_expectations.CalleeExpectsSomeAudio();
  media_expectations.CalleeExpectsSomeVideo();
  ASSERT_TRUE(ExpectNewFrames(media_expectations));
  // Send original offer to second callee and wait for settlement.
  second_callee->ReceiveSdpMessage(SdpType::kOffer, saved_offer);
  EXPECT_TRUE(WaitUntil([&] { return caller()->SignalingStateStable(); }));
  WaitConnected(/* prAnswer= */ false, caller(), second_callee.get());
  ASSERT_FALSE(HasFailure());
}

TEST_F(PeerConnectionPrAnswerSwitchTest, MediaWithCcfbFirstThenTwcc) {
  // CCFB negotiation is asymmetric: the generator sets the flag but doesn't
  // add it to codecs' feedback_params, while the parser adds it to codecs'
  // feedback_params. This causes false positive munging detection (71, 86)
  // when the prAnswer is re-parsed.
  SetFieldTrials(
      "WebRTC-RFC8888CongestionControlFeedback/Enabled,offer:true/"
      "WebRTC-NoSdpMangleAllowForTesting/Enabled,71,86/");
  SetFieldTrials("Callee2",
                 "WebRTC-RFC8888CongestionControlFeedback/Disabled/");
  std::unique_ptr<PeerConnectionIntegrationWrapper> second_callee =
      SetupCallee2(/* addTurn= */ false, /* create_media_engine= */ true);
  std::string saved_offer;
  caller()->AddAudioVideoTracks();
  caller()->SetGeneratedSdpMunger(
      [&](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        sdp->ToString(&saved_offer);
      });
  callee()->SetGeneratedSdpMunger(
      [](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        SetSdpType(sdp, SdpType::kPrAnswer);
      });
  caller()->CreateAndSetAndSignalOffer();
  ASSERT_TRUE(WaitUntil([&] {
    return caller()->pc()->signaling_state() ==
           PeerConnectionInterface::kHaveRemotePrAnswer;
  }));
  WaitConnected(/* prAnswer= */ true, caller(), callee());
  MediaExpectations media_expectations;
  media_expectations.CalleeExpectsSomeAudio();
  media_expectations.CalleeExpectsSomeVideo();
  ASSERT_TRUE(ExpectNewFrames(media_expectations));
  PeerConnection* caller_pc_internal = caller()->pc_internal();
  EXPECT_THAT(WaitUntil(
                  [&] {
                    return caller_pc_internal
                        ->FeedbackAccordingToRfc8888CountForTesting();
                  },
                  Gt(0)),
              IsRtcOk());
  // There should be no transport-cc generated.
  EXPECT_THAT(
      caller_pc_internal->FeedbackAccordingToTransportCcCountForTesting(),
      Eq(0));
  // The final answer does TWCC and send audio and video.
  second_callee->AddAudioVideoTracks();
  second_callee->ReceiveSdpMessage(SdpType::kOffer, saved_offer);
  EXPECT_TRUE(WaitUntil([&] { return caller()->SignalingStateStable(); }));
  WaitConnected(/* prAnswer= */ false, caller(), second_callee.get());
  ASSERT_FALSE(HasFailure());

  int old_ccfb_count =
      caller_pc_internal->FeedbackAccordingToRfc8888CountForTesting();
  int old_twcc_count =
      caller_pc_internal->FeedbackAccordingToTransportCcCountForTesting();
  EXPECT_THAT(WaitUntil(
                  [&] {
                    return caller_pc_internal
                        ->FeedbackAccordingToTransportCcCountForTesting();
                  },
                  Gt(old_twcc_count)),
              IsRtcOk());
  // These expects are easier to interpret than the WaitUntil log result.
  EXPECT_THAT(
      caller_pc_internal->FeedbackAccordingToTransportCcCountForTesting(),
      Gt(old_twcc_count));
  EXPECT_THAT(caller_pc_internal->FeedbackAccordingToRfc8888CountForTesting(),
              Eq(old_ccfb_count));

  PeerConnection* second_callee_pc_internal = second_callee->pc_internal();
  EXPECT_THAT(WaitUntil(
                  [&] {
                    return second_callee_pc_internal
                        ->FeedbackAccordingToTransportCcCountForTesting();
                  },
                  Gt(0)),
              IsRtcOk());
}

#ifdef WEBRTC_HAVE_SCTP
// Verifies switching from a provisional answerer to a final answerer over TURN
// when the caller is the active DTLS client using DTLS 1.3 + ML-KEM768 (PQC)
// and the first callee's ServerHello is already in flight on the wire.
TEST_F(PeerConnectionPrAnswerSwitchTest,
       Dtls13PqcActiveCallerSwitchWhileServerHelloInFlight) {
  std::atomic<int> caller_sent_on_dc(0);
  std::atomic<int> callee2_sent_on_dc(0);

  constexpr char kPqcFieldTrials[] =
      "WebRTC-ForceDtls13/Enabled/WebRTC-EnableDtlsPqc/Enabled/"
      "WebRTC-InvalidateRemoteIceOnDtlsFingerprintChange/Enabled/";
  SetFieldTrials(kPqcFieldTrials);
  SetFieldTrials("Callee2", kPqcFieldTrials);

  virtual_socket_server()->set_delay_mean(100);
  virtual_socket_server()->UpdateDelayDistribution();

  auto callee2 = SetupCallee2AndDc(/* addTurn= */ true);
  std::string saved_offer;
  caller()->SetGeneratedSdpMunger(
      [&](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        sdp->ToString(&saved_offer);
      });
  // Have both callees see setup:active on the incoming offer so CreateAnswer
  // naturally negotiates setup:passive and the caller takes SSL_CLIENT.
  auto set_offer_active =
      [](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        for (TransportInfo& transport_info :
             sdp->description()->transport_infos()) {
          transport_info.description.connection_role = CONNECTIONROLE_ACTIVE;
        }
      };
  callee()->SetReceivedSdpMunger(set_offer_active);
  callee2->SetReceivedSdpMunger(set_offer_active);
  callee()->SetGeneratedSdpMunger(
      [](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        SetSdpType(sdp, SdpType::kPrAnswer);
      });

  caller()->set_connection_change_callback([&](auto) {
    SendOnDatachannelWhenConnectedCallback(caller(), "KESO", caller_sent_on_dc);
  });
  caller()->data_observer()->set_state_change_callback([&](auto) {
    SendOnDatachannelWhenConnectedCallback(caller(), "KESO", caller_sent_on_dc);
  });
  callee2->set_connection_change_callback([&](auto) {
    SendOnDatachannelWhenConnectedCallback(callee2.get(), "KENT",
                                           callee2_sent_on_dc);
  });
  callee2->data_observer()->set_state_change_callback([&](auto) {
    SendOnDatachannelWhenConnectedCallback(callee2.get(), "KENT",
                                           callee2_sent_on_dc);
  });

  caller()->CreateAndSetAndSignalOffer();
  ASSERT_THAT(WaitUntil([&] { return caller()->pc()->signaling_state(); },
                        Eq(PeerConnectionInterface::kHaveRemotePrAnswer)),
              IsRtcOk());

  // Wait until callee1 receives caller's ~1.3 KB ML-KEM768 ClientHello and
  // places its ServerHello flight onto the delayed TURN path, then immediately
  // apply callee2's final answer while ServerHello #1 is still in flight.
  ASSERT_THAT(
      WaitUntil(
          [&] {
            auto sctp_transport_name =
                callee()->pc_internal()->sctp_transport_name();
            if (!sctp_transport_name.has_value()) {
              return uint64_t{0};
            }
            uint64_t bytes_received = 0;
            SendTask(network_thread(), [&] {
              auto stats_map =
                  callee()->pc_internal()->GetTransportStatsByNames(
                      {*sctp_transport_name});
              auto it = stats_map.find(*sctp_transport_name);
              if (it != stats_map.end() && !it->second.channel_stats.empty()) {
                bytes_received = it->second.channel_stats[0]
                                     .ice_transport_stats.bytes_received;
              }
            });
            return bytes_received;
          },
          Gt(1000u)),
      IsRtcOk());

  callee2->ReceiveSdpMessage(SdpType::kOffer, saved_offer);
  WaitConnectedAndDcOpen(/* prAnswer= */ false, caller(), callee2.get());
  VerifyReceivedDcMessages(caller(), "KENT", callee2_sent_on_dc);
  VerifyReceivedDcMessages(callee2.get(), "KESO", caller_sent_on_dc);
}

namespace {

class HeldSignalingReceiver : public SignalingMessageReceiver {
 public:
  void ReceiveSdpMessage(SdpType type, const std::string& msg) override {
    sdp_type = type;
    sdp = msg;
  }
  void ReceiveIceMessage(const std::string& sdp_mid,
                         int sdp_mline_index,
                         const std::string& msg) override {
    candidates.push_back({sdp_mid, sdp_mline_index, msg});
  }

  struct HeldCandidate {
    std::string sdp_mid;
    int sdp_mline_index;
    std::string msg;
  };

  SdpType sdp_type = SdpType::kAnswer;
  std::string sdp;
  std::vector<HeldCandidate> candidates;
};

}  // namespace

// Verifies switching to a second callee that received the offer concurrently
// and sent early STUN checks whose peer-reflexive connection was pruned while
// the first callee was selected.
TEST_F(PeerConnectionPrAnswerSwitchTest,
       SwitchCalleeAfterEarlyPrflxConnectionPruned) {
  std::atomic<int> caller_sent_on_dc(0);
  std::atomic<int> callee2_sent_on_dc(0);

  SetFieldTrials("WebRTC-InvalidateRemoteIceOnDtlsFingerprintChange/Enabled/");

  HeldSignalingReceiver held_callee2_signaling;
  auto callee2 = SetupCallee2AndDc(/* addTurn= */ false);
  callee2->set_signaling_message_receiver(&held_callee2_signaling);

  std::string saved_offer;
  caller()->SetGeneratedSdpMunger(
      [&](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        sdp->ToString(&saved_offer);
      });
  callee()->SetGeneratedSdpMunger(
      [](std::unique_ptr<SessionDescriptionInterface>& sdp) {
        SetSdpType(sdp, SdpType::kPrAnswer);
      });

  caller()->CreateAndSetAndSignalOffer();
  WaitConnectedAndDcOpen(/* prAnswer= */ true, caller(), callee());

  // Deliver the offer and caller's gathered candidates to callee2 while
  // holding callee2's answer/candidates from caller, simulating a second
  // ringing endpoint sending early STUN binding requests.
  callee2->ReceiveSdpMessage(SdpType::kOffer, saved_offer);
  ASSERT_THAT(
      WaitUntil([&] { return !held_callee2_signaling.sdp.empty(); }, IsTrue()),
      IsRtcOk());
  const SessionDescriptionInterface* caller_local =
      caller()->pc()->local_description();
  ASSERT_NE(caller_local, nullptr);
  for (size_t i = 0; i < caller_local->number_of_mediasections(); ++i) {
    const IceCandidateCollection* section_candidates =
        caller_local->candidates(i);
    for (size_t j = 0; j < section_candidates->count(); ++j) {
      std::string cand_sdp;
      ASSERT_TRUE(section_candidates->at(j)->ToString(&cand_sdp));
      callee2->ReceiveIceMessage(section_candidates->at(j)->sdp_mid(),
                                 section_candidates->at(j)->sdp_mline_index(),
                                 cand_sdp);
    }
  }

  // Wait until caller creates and prunes (timeout == true) the peer-reflexive
  // connection from callee2's early STUN checks.
  ASSERT_THAT(
      WaitUntil(
          [&] {
            auto sctp_transport_name =
                caller()->pc_internal()->sctp_transport_name();
            if (!sctp_transport_name.has_value()) {
              return false;
            }
            bool has_pruned_prflx = false;
            SendTask(network_thread(), [&] {
              auto stats_map =
                  caller()->pc_internal()->GetTransportStatsByNames(
                      {*sctp_transport_name});
              auto it = stats_map.find(*sctp_transport_name);
              if (it == stats_map.end() || it->second.channel_stats.empty()) {
                return;
              }
              for (const ConnectionInfo& info :
                   it->second.channel_stats[0]
                       .ice_transport_stats.connection_infos) {
                if (info.remote_candidate.is_prflx() && info.timeout) {
                  has_pruned_prflx = true;
                  break;
                }
              }
            });
            return has_pruned_prflx;
          },
          IsTrue()),
      IsRtcOk());

  caller()->set_connection_change_callback([&](auto) {
    SendOnDatachannelWhenConnectedCallback(caller(), "KESO", caller_sent_on_dc);
  });
  caller()->data_observer()->set_state_change_callback([&](auto) {
    SendOnDatachannelWhenConnectedCallback(caller(), "KESO", caller_sent_on_dc);
  });
  callee2->set_connection_change_callback([&](auto) {
    SendOnDatachannelWhenConnectedCallback(callee2.get(), "KENT",
                                           callee2_sent_on_dc);
  });
  callee2->data_observer()->set_state_change_callback([&](auto) {
    SendOnDatachannelWhenConnectedCallback(callee2.get(), "KENT",
                                           callee2_sent_on_dc);
  });

  // Now deliver callee2's final answer and candidates to caller.
  callee2->set_signaling_message_receiver(caller());
  caller()->ReceiveSdpMessage(held_callee2_signaling.sdp_type,
                              held_callee2_signaling.sdp);
  for (const auto& cand : held_callee2_signaling.candidates) {
    caller()->ReceiveIceMessage(cand.sdp_mid, cand.sdp_mline_index, cand.msg);
  }

  WaitConnectedAndDcOpen(/* prAnswer= */ false, caller(), callee2.get());
  VerifyReceivedDcMessages(caller(), "KENT", callee2_sent_on_dc);
  VerifyReceivedDcMessages(callee2.get(), "KESO", caller_sent_on_dc);
  // Superseded callee1 should receive DTLS close_notify and close its DTLS and
  // data channel transports.
  EXPECT_THAT(WaitUntil(
                  [&] {
                    DtlsTransportState state = DtlsTransportState::kNew;
                    SendTask(network_thread(), [&] {
                      auto sctp = callee()->pc()->GetSctpTransport();
                      if (sctp && sctp->dtls_transport()) {
                        state = sctp->dtls_transport()->Information().state();
                      }
                    });
                    return state;
                  },
                  Eq(DtlsTransportState::kClosed)),
              IsRtcOk());
  EXPECT_THAT(WaitUntil([&] { return callee()->data_channel()->state(); },
                        Eq(DataChannelInterface::kClosed)),
              IsRtcOk());
}
#endif  // WEBRTC_HAVE_SCTP

}  // namespace webrtc
