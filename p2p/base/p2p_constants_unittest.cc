/*
 *  Copyright 2026 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "p2p/base/p2p_constants.h"

#include "test/gtest.h"

namespace webrtc {
namespace {

TEST(P2PConstantsTest, IsDnsHostnameMatchesNames) {
  EXPECT_TRUE(IsDnsHostname("example.org"));
  EXPECT_TRUE(IsDnsHostname("example.org."));
  EXPECT_TRUE(IsDnsHostname("example.local"));
  EXPECT_TRUE(IsDnsHostname("localhost"));
}

TEST(P2PConstantsTest, IsDnsHostnameDoesNotMatchIpLiterals) {
  EXPECT_FALSE(IsDnsHostname(""));
  EXPECT_FALSE(IsDnsHostname("1.2.3.4"));
  EXPECT_FALSE(IsDnsHostname("::1"));
  EXPECT_FALSE(IsDnsHostname("2001:db8::1"));
}

}  // namespace
}  // namespace webrtc
