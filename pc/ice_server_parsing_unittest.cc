/*
 *  Copyright 2012 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "pc/ice_server_parsing.h"

#include <cstddef>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "api/peer_connection_interface.h"
#include "api/rtc_error.h"
#include "api/test/rtc_error_matchers.h"
#include "p2p/base/port.h"
#include "p2p/base/port_allocator.h"
#include "rtc_base/ip_address.h"
#include "rtc_base/net_helper.h"
#include "rtc_base/socket_address.h"
#include "test/gmock.h"
#include "test/gtest.h"

namespace webrtc {

using ::testing::Contains;
using ::testing::Not;
using ::testing::SizeIs;

class IceServerParsingTest : public ::testing::Test {
 public:
  // Convenience functions for parsing a single URL. Result is stored in
  // `stun_servers_` and `turn_servers_`.
  bool ParseUrl(const std::string& url) {
    return ParseUrl(url, std::string(), std::string());
  }

  bool ParseTurnUrl(const std::string& url) {
    return ParseUrl(url, "username", "password");
  }

  bool ParseUrl(const std::string& url,
                const std::string& username,
                const std::string& password) {
    return ParseUrl(
        url, username, password,
        PeerConnectionInterface::TlsCertPolicy::kTlsCertPolicySecure);
  }

  bool ParseUrl(const std::string& url,
                const std::string& username,
                const std::string& password,
                PeerConnectionInterface::TlsCertPolicy tls_certificate_policy) {
    return ParseUrl(url, username, password, tls_certificate_policy, "");
  }

  bool ParseUrl(const std::string& url,
                const std::string& username,
                const std::string& password,
                PeerConnectionInterface::TlsCertPolicy tls_certificate_policy,
                const std::string& hostname) {
    stun_servers_.clear();
    turn_servers_.clear();
    PeerConnectionInterface::IceServers servers;
    PeerConnectionInterface::IceServer server;
    server.urls.push_back(url);
    server.username = username;
    server.password = password;
    server.tls_cert_policy = tls_certificate_policy;
    server.hostname = hostname;
    servers.push_back(server);
    return ParseIceServersOrError(servers, &stun_servers_, &turn_servers_).ok();
  }

 protected:
  ServerAddresses stun_servers_;
  std::vector<RelayServerConfig> turn_servers_;
};

// Make sure all STUN/TURN prefixes are parsed correctly.
TEST_F(IceServerParsingTest, ParseStunPrefixes) {
  EXPECT_TRUE(ParseUrl("stun:hostname"));
  EXPECT_EQ(1U, stun_servers_.size());
  EXPECT_EQ(0U, turn_servers_.size());

  EXPECT_TRUE(ParseUrl("stuns:hostname"));
  EXPECT_EQ(1U, stun_servers_.size());
  EXPECT_EQ(0U, turn_servers_.size());

  EXPECT_TRUE(ParseTurnUrl("turn:hostname"));
  EXPECT_EQ(0U, stun_servers_.size());
  EXPECT_EQ(1U, turn_servers_.size());
  EXPECT_EQ(PROTO_UDP, turn_servers_[0].ports[0].proto);

  EXPECT_TRUE(ParseTurnUrl("turns:hostname"));
  EXPECT_EQ(0U, stun_servers_.size());
  EXPECT_EQ(1U, turn_servers_.size());
  EXPECT_EQ(PROTO_TLS, turn_servers_[0].ports[0].proto);
  EXPECT_TRUE(turn_servers_[0].tls_cert_policy ==
              TlsCertPolicy::TLS_CERT_POLICY_SECURE);

  EXPECT_TRUE(ParseUrl(
      "turns:hostname", "username", "password",
      PeerConnectionInterface::TlsCertPolicy::kTlsCertPolicyInsecureNoCheck));
  EXPECT_EQ(0U, stun_servers_.size());
  EXPECT_EQ(1U, turn_servers_.size());
  EXPECT_TRUE(turn_servers_[0].tls_cert_policy ==
              TlsCertPolicy::TLS_CERT_POLICY_INSECURE_NO_CHECK);
  EXPECT_EQ(PROTO_TLS, turn_servers_[0].ports[0].proto);

  // invalid prefixes
  EXPECT_FALSE(ParseUrl("stunn:hostname"));
  EXPECT_FALSE(ParseUrl(":hostname"));
  EXPECT_FALSE(ParseUrl(":"));
  EXPECT_FALSE(ParseUrl(""));
}

TEST_F(IceServerParsingTest, VerifyDefaults) {
  // TURNS defaults
  EXPECT_TRUE(ParseTurnUrl("turns:hostname"));
  EXPECT_EQ(1U, turn_servers_.size());
  EXPECT_EQ(5349, turn_servers_[0].ports[0].address.port());
  EXPECT_EQ(PROTO_TLS, turn_servers_[0].ports[0].proto);

  // TURN defaults
  EXPECT_TRUE(ParseTurnUrl("turn:hostname"));
  EXPECT_EQ(1U, turn_servers_.size());
  EXPECT_EQ(3478, turn_servers_[0].ports[0].address.port());
  EXPECT_EQ(PROTO_UDP, turn_servers_[0].ports[0].proto);

  // STUN defaults
  EXPECT_TRUE(ParseUrl("stun:hostname"));
  EXPECT_EQ(1U, stun_servers_.size());
  EXPECT_EQ(3478, stun_servers_.begin()->port());
}

// Check that the 6 combinations of IPv4/IPv6/hostname and with/without port
// can be parsed correctly.
TEST_F(IceServerParsingTest, ParseHostnameAndPort) {
  EXPECT_TRUE(ParseUrl("stun:1.2.3.4:1234"));
  EXPECT_EQ(1U, stun_servers_.size());
  EXPECT_EQ("1.2.3.4", stun_servers_.begin()->hostname());
  EXPECT_EQ(1234, stun_servers_.begin()->port());

  EXPECT_TRUE(ParseUrl("stun:[1:2:3:4:5:6:7:8]:4321"));
  EXPECT_EQ(1U, stun_servers_.size());
  EXPECT_EQ("1:2:3:4:5:6:7:8", stun_servers_.begin()->hostname());
  EXPECT_EQ(4321, stun_servers_.begin()->port());

  EXPECT_TRUE(ParseUrl("stun:hostname:9999"));
  EXPECT_EQ(1U, stun_servers_.size());
  EXPECT_EQ("hostname", stun_servers_.begin()->hostname());
  EXPECT_EQ(9999, stun_servers_.begin()->port());

  EXPECT_TRUE(ParseUrl("stun:1.2.3.4"));
  EXPECT_EQ(1U, stun_servers_.size());
  EXPECT_EQ("1.2.3.4", stun_servers_.begin()->hostname());
  EXPECT_EQ(3478, stun_servers_.begin()->port());

  EXPECT_TRUE(ParseUrl("stun:[1:2:3:4:5:6:7:8]"));
  EXPECT_EQ(1U, stun_servers_.size());
  EXPECT_EQ("1:2:3:4:5:6:7:8", stun_servers_.begin()->hostname());
  EXPECT_EQ(3478, stun_servers_.begin()->port());

  EXPECT_TRUE(ParseUrl("stun:hostname"));
  EXPECT_EQ(1U, stun_servers_.size());
  EXPECT_EQ("hostname", stun_servers_.begin()->hostname());
  EXPECT_EQ(3478, stun_servers_.begin()->port());

  // Both TURN IP and host exist
  EXPECT_TRUE(
      ParseUrl("turn:1.2.3.4:1234", "username", "password",
               PeerConnectionInterface::TlsCertPolicy::kTlsCertPolicySecure,
               "hostname"));
  EXPECT_EQ(1U, turn_servers_.size());
  SocketAddress address = turn_servers_[0].ports[0].address;
  EXPECT_EQ("hostname", address.hostname());
  EXPECT_EQ(1234, address.port());
  EXPECT_FALSE(address.IsUnresolvedIP());
  EXPECT_EQ("1.2.3.4", address.ipaddr().ToString());

  // Try some invalid hostname:port strings.
  EXPECT_FALSE(ParseUrl("stun:hostname:99a99"));
  EXPECT_FALSE(ParseUrl("stun:hostname:-1"));
  EXPECT_FALSE(ParseUrl("stun:hostname:port:more"));
  EXPECT_FALSE(ParseUrl("stun:hostname:port more"));
  EXPECT_FALSE(ParseUrl("stun:hostname:"));
  EXPECT_FALSE(ParseUrl("stun:[1:2:3:4:5:6:7:8]junk:1000"));
  EXPECT_FALSE(ParseUrl("stun::5555"));
  EXPECT_FALSE(ParseUrl("stun:"));
  // Test illegal URLs according to RFC 3986 (URI generic syntax)
  // and RFC 7064 (URI schemes for STUN and TURN)
  EXPECT_FALSE(ParseUrl("stun:/hostname"));  // / is not allowed
  EXPECT_FALSE(ParseUrl("stun:?hostname"));  // ? is not allowed
  EXPECT_FALSE(ParseUrl("stun:#hostname"));  // # is not allowed
  // STUN explicitly forbids query parameters.
  EXPECT_FALSE(ParseUrl("stun:hostname?transport=udp"));
}

// Test parsing the "?transport=xxx" part of the URL.
TEST_F(IceServerParsingTest, ParseTransport) {
  EXPECT_TRUE(ParseTurnUrl("turn:hostname:1234?transport=tcp"));
  EXPECT_EQ(1U, turn_servers_.size());
  EXPECT_EQ(PROTO_TCP, turn_servers_[0].ports[0].proto);

  EXPECT_TRUE(ParseTurnUrl("turn:hostname?transport=udp"));
  EXPECT_EQ(1U, turn_servers_.size());
  EXPECT_EQ(PROTO_UDP, turn_servers_[0].ports[0].proto);

  EXPECT_FALSE(ParseTurnUrl("turn:hostname?transport=invalid"));
  EXPECT_FALSE(ParseTurnUrl("turn:hostname?transport="));
  EXPECT_FALSE(ParseTurnUrl("turn:hostname?="));
  EXPECT_FALSE(ParseTurnUrl("turn:hostname?"));
  EXPECT_FALSE(ParseTurnUrl("?"));
  EXPECT_FALSE(ParseTurnUrl("turn:hostname?transport=tcp?extra"));
  EXPECT_FALSE(ParseTurnUrl("turn:hostname?transport=tcp=extra"));
  EXPECT_FALSE(ParseTurnUrl("turn:hostname?foo=bar?baz=qux"));
}

struct ValidIpv6StunUrlTestCase {
  absl::string_view test_name;
  absl::string_view url;
  absl::string_view expected_hostname;
  int expected_port;
};

class IceServerParsingValidIpv6StunUrlTest
    : public IceServerParsingTest,
      public ::testing::WithParamInterface<ValidIpv6StunUrlTestCase> {};

TEST_P(IceServerParsingValidIpv6StunUrlTest, ParsesBracketedIpv6Literal) {
  const ValidIpv6StunUrlTestCase& test_case = GetParam();
  EXPECT_TRUE(ParseUrl(std::string(test_case.url)));
  ASSERT_EQ(stun_servers_.size(), 1U);
  const SocketAddress& address = *stun_servers_.begin();
  EXPECT_EQ(address.hostname(), test_case.expected_hostname);
  EXPECT_EQ(address.port(), test_case.expected_port);
  EXPECT_FALSE(address.IsUnresolvedIP());
}

constexpr ValidIpv6StunUrlTestCase kValidIpv6StunUrls[] = {
    {"Unspecified", "stun:[::]", "::", 3478},
    {"LoopbackWithPort", "stun:[::1]:3479", "::1", 3479},
    {"TrailingDoubleColon", "stun:[2001:db8::]", "2001:db8::", 3478},
    {"EightGroups", "stun:[1:2:3:4:5:6:7:8]:3480", "1:2:3:4:5:6:7:8", 3480},
    {"UppercaseHex", "stun:[2001:DB8::1]:3481", "2001:DB8::1", 3481},
    {"Ipv4Mapped", "stun:[::ffff:192.0.2.128]:3482", "::ffff:192.0.2.128",
     3482},
    {"Ipv4MappedAny", "stun:[::ffff:0.0.0.0]:3483", "::ffff:0.0.0.0", 3483},
    {"EmbeddedIpv4WithDoubleColon", "stun:[::1:2:3:4:5:192.0.2.1]:3484",
     "::1:2:3:4:5:192.0.2.1", 3484},
    {"EmbeddedIpv4WithSixGroups", "stun:[1:2:3:4:5:6:192.0.2.1]:3485",
     "1:2:3:4:5:6:192.0.2.1", 3485},
};

INSTANTIATE_TEST_SUITE_P(
    IceServerParsingTest,
    IceServerParsingValidIpv6StunUrlTest,
    ::testing::ValuesIn(kValidIpv6StunUrls),
    [](const ::testing::TestParamInfo<ValidIpv6StunUrlTestCase>& info) {
      return std::string(info.param.test_name);
    });

TEST_F(IceServerParsingTest, ParseTurnsUrlWithBracketedIpv6Literal) {
  EXPECT_TRUE(ParseTurnUrl("turns:[2001:db8::1]:5350"));
  ASSERT_EQ(turn_servers_.size(), 1U);
  EXPECT_EQ(turn_servers_[0].ports[0].address.hostname(), "2001:db8::1");
  EXPECT_EQ(turn_servers_[0].ports[0].address.port(), 5350);
  EXPECT_FALSE(turn_servers_[0].ports[0].address.IsUnresolvedIP());
}

TEST_F(IceServerParsingTest, ParseTurnUrlWithBracketedIpv6LiteralAndTransport) {
  EXPECT_TRUE(ParseTurnUrl("turn:[::1]:3479?transport=tcp"));
  ASSERT_EQ(turn_servers_.size(), 1U);
  EXPECT_EQ(turn_servers_[0].ports[0].address.hostname(), "::1");
  EXPECT_EQ(turn_servers_[0].ports[0].address.port(), 3479);
  EXPECT_EQ(turn_servers_[0].ports[0].proto, PROTO_TCP);
}

constexpr absl::string_view kInvalidBracketedUrls[] = {
    "turns:[::1]:6667/#]:5349",
    "turn:[::1]:6667/#]:3478?transport=tcp",
    "turns:[2001:db8::1]:25/#]:5349",
    "stun:[::1]trailing",
    "stun:[::1]trailing:1000",
    "stun:[::1]/path",
    "stun:[::1]#frag",
    "stun:[::1]:",
    "stun:[::1]:99a99",
    "stun:[::1]:5349:6667",
    "stun:[::1",
    "stun:[]",
    "stun:[]:3478",
    "stun:[[::1]]",
    "stun:[1.2.3.4]:3478",
    "stun:[example.net]:3478",
    "stun:[::+1]:3478",
    "stun:[::-1]:3478",
    "stun:[::0X1]:3478",
    "stun:[:: 1]:3478",
    "stun:[::ffff:192.0.2.256]:3478",
    "stun:[::ffff:192.0..1]:3478",
    "stun:[::ffff:192.0.2.a]:3478",
    "stun:[1:2:3:4:5:6:7]:3478",
    "stun:[1:2:3:4:5:192.0.2.1::]:3478",
    "stun:[:::1]:3478",
    "stun:[1::2::3]:3478",
    absl::string_view("stun:[::1\0]:3478", 16),
    absl::string_view("turns:[::1\0]:6667/#]:5349", 25),
    "stun:[\xc3\xa9]:3478",
};

class IceServerParsingInvalidBracketedUrlTest
    : public IceServerParsingTest,
      public ::testing::WithParamInterface<absl::string_view> {};

TEST_P(IceServerParsingInvalidBracketedUrlTest, RejectsUrl) {
  PeerConnectionInterface::IceServer server;
  server.urls.push_back(std::string(GetParam()));
  server.username = "username";
  server.password = "password";
  EXPECT_THAT(ParseIceServersOrError({server}, &stun_servers_, &turn_servers_),
              IsRtcErrorWithType(RTCErrorType::SYNTAX_ERROR));
}

INSTANTIATE_TEST_SUITE_P(IceServerParsingTest,
                         IceServerParsingInvalidBracketedUrlTest,
                         ::testing::ValuesIn(kInvalidBracketedUrls));

// Reject pre-RFC 7065 syntax with ICE username contained in URL.
TEST_F(IceServerParsingTest, ParseRejectsUsername) {
  EXPECT_FALSE(ParseTurnUrl("turn:user@hostname"));
}

// Test that username and password from IceServer is copied into the resulting
// RelayServerConfig.
TEST_F(IceServerParsingTest, CopyUsernameAndPasswordFromIceServer) {
  EXPECT_TRUE(ParseUrl("turn:hostname", "username", "password"));
  EXPECT_EQ(1U, turn_servers_.size());
  EXPECT_EQ("username", turn_servers_[0].credentials.username);
  EXPECT_EQ("password", turn_servers_[0].credentials.password);
}

// Ensure that if a server has multiple URLs, each one is parsed.
TEST_F(IceServerParsingTest, ParseMultipleUrls) {
  PeerConnectionInterface::IceServers servers;
  PeerConnectionInterface::IceServer server;
  server.urls.push_back("stun:hostname");
  server.urls.push_back("turn:hostname");
  server.username = "foo";
  server.password = "bar";
  servers.push_back(server);
  EXPECT_TRUE(
      ParseIceServersOrError(servers, &stun_servers_, &turn_servers_).ok());
  EXPECT_EQ(1U, stun_servers_.size());
  EXPECT_EQ(1U, turn_servers_.size());
}

TEST_F(IceServerParsingTest, TooLongUsername) {
  // 509 characters is the maximum length of the username field in RFC 8489.
  std::string k509Characters =
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
      "aaaaa";
  ASSERT_EQ(k509Characters.size(), 509u);
  // 509 characters is supported.
  EXPECT_TRUE(ParseUrl("turn:hostname", k509Characters, "password"));

  // 510 is not supported.
  PeerConnectionInterface::IceServers servers;
  PeerConnectionInterface::IceServer server;
  server.urls.push_back("turn:hostname");
  server.username = k509Characters + "b";
  server.password = "password";
  servers.push_back(server);
  stun_servers_.clear();
  turn_servers_.clear();
  auto error = ParseIceServersOrError(servers, &stun_servers_, &turn_servers_);
  EXPECT_FALSE(error.ok());
  EXPECT_EQ(error.type(), RTCErrorType::INVALID_PARAMETER);
}

TEST_F(IceServerParsingTest, CapsStunServersInConfiguration) {
  PeerConnectionInterface::RTCConfiguration config;
  PeerConnectionInterface::IceServer server;
  // Duplicate of the first server should not consume an extra slot.
  server.urls.push_back("stun:z-first.example:3478");
  server.urls.push_back("stun:z-first.example:3478");
  for (size_t i = 1; i < kMaxStunServers; ++i) {
    server.urls.push_back("stun:host" + std::to_string(i) + ".example:3478");
  }
  // Extra servers beyond kMaxStunServers (including lexicographically smaller
  // hostname) should be ignored while keeping the first kMaxStunServers.
  server.urls.push_back("stun:a-ignored1.example:3478");
  server.urls.push_back("stun:a-ignored2.example:3478");
  config.servers.push_back(server);

  stun_servers_.clear();
  turn_servers_.clear();
  RTCError error = ParseAndValidateIceServersFromConfiguration(
      config, stun_servers_, turn_servers_);
  EXPECT_TRUE(error.ok());
  EXPECT_THAT(stun_servers_, SizeIs(kMaxStunServers));
  EXPECT_THAT(stun_servers_, Contains(SocketAddress("z-first.example", 3478)));
  EXPECT_THAT(stun_servers_,
              Not(Contains(SocketAddress("a-ignored1.example", 3478))));
  EXPECT_THAT(stun_servers_,
              Not(Contains(SocketAddress("a-ignored2.example", 3478))));
}

TEST_F(IceServerParsingTest, ValidatesSyntaxOfStunServersBeyondCap) {
  PeerConnectionInterface::RTCConfiguration config;
  PeerConnectionInterface::IceServer server;
  for (size_t i = 0; i < kMaxStunServers; ++i) {
    server.urls.push_back("stun:host" + std::to_string(i) + ".example:3478");
  }
  server.urls.push_back("stun:/invalid-hostname");
  config.servers.push_back(server);

  stun_servers_.clear();
  turn_servers_.clear();
  RTCError error = ParseAndValidateIceServersFromConfiguration(
      config, stun_servers_, turn_servers_);
  EXPECT_FALSE(error.ok());
  EXPECT_EQ(error.type(), RTCErrorType::SYNTAX_ERROR);
}

}  // namespace webrtc
