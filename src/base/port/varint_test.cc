// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "base/port/varint.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "base/port/varint_internal.h"
#include "testing/gunit.h"

namespace mozc::port {
namespace {

TEST(VarintTest, BasicEncodeAndParse32Test) {
  const std::vector<uint32_t> test_cases = {
      0,     1,     127,   128,     255,     256,        16383,
      16384, 65535, 65536, 2097151, 2097152, 0x7FFFFFFF, 0xFFFFFFFF,
  };

  for (const uint32_t original : test_cases) {
    char buf[Varint::kMax32];
    char* end = Varint::Encode32(buf, original);
    const int written = end - buf;
    EXPECT_GT(written, 0);
    EXPECT_LE(written, Varint::kMax32);

    uint32_t parsed = 0;
    const char* read_end = Varint::Parse32(buf, &parsed);
    EXPECT_NE(read_end, nullptr);
    EXPECT_EQ(read_end - buf, written);
    EXPECT_EQ(parsed, original);
  }
}

TEST(VarintTest, PortVarintNamespaceTest) {
  char buf[port::Varint::kMax32];
  char* end = port::Varint::Encode32(buf, 12345);
  uint32_t parsed = 0;
  const char* read_end = port::Varint::Parse32(buf, &parsed);
  EXPECT_NE(read_end, nullptr);
  EXPECT_EQ(read_end, end);
  EXPECT_EQ(parsed, 12345);
}

TEST(VarintTest, MultipleValuesTest) {
  char buf[Varint::kMax32 * 3];
  char* p = buf;
  p = Varint::Encode32(p, 10);
  p = Varint::Encode32(p, 1000);
  p = Varint::Encode32(p, 100000);

  const char* read_p = buf;
  uint32_t v1 = 0;
  read_p = Varint::Parse32(read_p, &v1);
  EXPECT_NE(read_p, nullptr);
  EXPECT_EQ(v1, 10);

  uint32_t v2 = 0;
  read_p = Varint::Parse32(read_p, &v2);
  EXPECT_NE(read_p, nullptr);
  EXPECT_EQ(v2, 1000);

  uint32_t v3 = 0;
  read_p = Varint::Parse32(read_p, &v3);
  EXPECT_NE(read_p, nullptr);
  EXPECT_EQ(v3, 100000);

  EXPECT_EQ(read_p, p);
}

TEST(VarintTest, Append32AndParse32WithLimitTest) {
  const std::vector<uint32_t> values = {
      0,       1,       127,        128,        16383,      16384,
      2097151, 2097152, 0x0FFFFFFF, 0x10000000, 0x7FFFFFFF, 0xFFFFFFFF,
  };

  std::string encoded = "prefix";
  const size_t prefix_len = encoded.size();
  for (const uint32_t v : values) {
    port::internal::Varint::Append32(&encoded, v);
  }
  EXPECT_EQ(encoded.substr(0, prefix_len), "prefix");

  const char* p = encoded.data() + prefix_len;
  const char* const limit = encoded.data() + encoded.size();
  for (const uint32_t expected : values) {
    uint32_t parsed = 0;
    p = port::internal::Varint::Parse32WithLimit(p, limit, &parsed);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(parsed, expected);
  }
  EXPECT_EQ(p, limit);

  // Empty and inverted ranges fail without modifying output.
  constexpr uint32_t kSentinel = 0xDEADBEEF;
  uint32_t out = kSentinel;
  EXPECT_EQ(port::internal::Varint::Parse32WithLimit(limit, limit, &out),
            nullptr);
  EXPECT_EQ(out, kSentinel);
  EXPECT_EQ(port::internal::Varint::Parse32WithLimit(limit, limit - 1, &out),
            nullptr);
  EXPECT_EQ(out, kSentinel);

  // Truncated encodings of every length fail without modifying output, and
  // exact-length heap buffers succeed with no trailing padding.
  for (const uint32_t v : values) {
    std::string single;
    port::internal::Varint::Append32(&single, v);
    const std::vector<char> exact(single.begin(), single.end());
    for (size_t len = 0; len < exact.size(); ++len) {
      out = kSentinel;
      EXPECT_EQ(port::internal::Varint::Parse32WithLimit(
                    exact.data(), exact.data() + len, &out),
                nullptr);
      EXPECT_EQ(out, kSentinel);
    }
    out = kSentinel;
    const char* const end = port::internal::Varint::Parse32WithLimit(
        exact.data(), exact.data() + exact.size(), &out);
    EXPECT_EQ(end, exact.data() + exact.size());
    EXPECT_EQ(out, v);
  }
}

TEST(VarintTest, InvalidVarintTest) {
  uint32_t val = 0;

  // 5th byte has overflow bits set (>= 0x10).
  const char overflow_buf[] = {static_cast<char>(0x80), static_cast<char>(0x80),
                               static_cast<char>(0x80), static_cast<char>(0x80),
                               static_cast<char>(0x10)};
  EXPECT_EQ(port::internal::Varint::Parse32(overflow_buf, &val), nullptr);

  // 5th byte has continuation bit set (>= 0x80).
  const char too_long_buf[] = {
      static_cast<char>(0x80), static_cast<char>(0x80),
      static_cast<char>(0x80), static_cast<char>(0x80),
      static_cast<char>(0x80), static_cast<char>(0x01)};
  EXPECT_EQ(port::internal::Varint::Parse32(too_long_buf, &val), nullptr);

  // Valid max 32-bit uint (0xFFFFFFFF). 5th byte is 0x0F (< 0x10).
  const char max_uint32_buf[] = {
      static_cast<char>(0xFF), static_cast<char>(0xFF), static_cast<char>(0xFF),
      static_cast<char>(0xFF), static_cast<char>(0x0F)};
  const char* read_end = port::internal::Varint::Parse32(max_uint32_buf, &val);
  EXPECT_NE(read_end, nullptr);
  EXPECT_EQ(read_end - max_uint32_buf, 5);
  EXPECT_EQ(val, 0xFFFFFFFF);
}

// Compatibility test to ensure gloop Varint and port internal Varint produce
// identical encoded bytes and decode identical values.
TEST(VarintTest, GloopCompatibilityTest) {
  std::vector<uint32_t> test_cases = {
      0,          1,          2,          126,        127,     128,
      129,        254,        255,        256,        16383,   16384,
      16385,      65535,      65536,      2097151,    2097152, 0x0FFFFFFF,
      0x10000000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF,
  };

  // Add bit-shift patterns.
  for (int i = 0; i < 32; ++i) {
    test_cases.push_back(1u << i);
    test_cases.push_back((1u << i) - 1);
    test_cases.push_back(~(1u << i));
  }

  // Add stepping values.
  for (uint32_t v = 0; v < 100000; v += 137) {
    test_cases.push_back(v);
  }

  for (const uint32_t val : test_cases) {
    char gloop_buf[port::Varint::kMax32] = {};
    char port_buf[port::internal::Varint::kMax32] = {};

    char* gloop_end = port::Varint::Encode32(gloop_buf, val);
    char* port_end = port::internal::Varint::Encode32(port_buf, val);

    const int gloop_len = gloop_end - gloop_buf;
    const int port_len = port_end - port_buf;

    ASSERT_EQ(gloop_len, port_len) << "Length mismatch for value: " << val;
    EXPECT_EQ(std::string(gloop_buf, gloop_len),
              std::string(port_buf, port_len))
        << "Encoded byte mismatch for value: " << val;

    // Cross-decode: Decode gloop encoded data using port Varint.
    uint32_t port_parsed = 0;
    const char* port_read_end =
        port::internal::Varint::Parse32(gloop_buf, &port_parsed);
    EXPECT_NE(port_read_end, nullptr);
    EXPECT_EQ(port_read_end - gloop_buf, gloop_len);
    EXPECT_EQ(port_parsed, val);

    // Cross-decode: Decode port encoded data using gloop Varint.
    uint32_t gloop_parsed = 0;
    const char* gloop_read_end = port::Varint::Parse32(port_buf, &gloop_parsed);
    EXPECT_NE(gloop_read_end, nullptr);
    EXPECT_EQ(gloop_read_end - port_buf, port_len);
    EXPECT_EQ(gloop_parsed, val);

    // Append32 and Parse32WithLimit compatibility.
    std::string gloop_str;
    std::string port_str;
    port::Varint::Append32(&gloop_str, val);
    port::internal::Varint::Append32(&port_str, val);
    EXPECT_EQ(gloop_str, port_str) << "Append32 mismatch for value: " << val;
    EXPECT_EQ(port_str, std::string(port_buf, port_len));

    uint32_t port_limit_parsed = 0;
    const char* port_limit_end = port::internal::Varint::Parse32WithLimit(
        gloop_str.data(), gloop_str.data() + gloop_str.size(),
        &port_limit_parsed);
    EXPECT_EQ(port_limit_end, gloop_str.data() + gloop_str.size());
    EXPECT_EQ(port_limit_parsed, val);

    uint32_t gloop_limit_parsed = 0;
    const char* gloop_limit_end = port::Varint::Parse32WithLimit(
        port_str.data(), port_str.data() + port_str.size(),
        &gloop_limit_parsed);
    EXPECT_EQ(gloop_limit_end, port_str.data() + port_str.size());
    EXPECT_EQ(gloop_limit_parsed, val);
  }
}

TEST(VarintTest, GloopInvalidCompatibilityTest) {
  uint32_t gloop_val = 0;
  uint32_t port_val = 0;

  // 5th byte overflow (>= 0x10).
  const char overflow_buf[] = {static_cast<char>(0x80), static_cast<char>(0x80),
                               static_cast<char>(0x80), static_cast<char>(0x80),
                               static_cast<char>(0x10)};
  EXPECT_EQ(port::Varint::Parse32(overflow_buf, &gloop_val), nullptr);
  EXPECT_EQ(port::internal::Varint::Parse32(overflow_buf, &port_val), nullptr);

  // 5th byte continuation bit set (>= 0x80).
  const char too_long_buf[] = {
      static_cast<char>(0x80), static_cast<char>(0x80),
      static_cast<char>(0x80), static_cast<char>(0x80),
      static_cast<char>(0x80), static_cast<char>(0x01)};
  EXPECT_EQ(port::Varint::Parse32(too_long_buf, &gloop_val), nullptr);
  EXPECT_EQ(port::internal::Varint::Parse32(too_long_buf, &port_val), nullptr);

  // Parse32WithLimit rejects overflow, overlong, and truncated inputs without
  // modifying output.
  constexpr uint32_t kSentinel = 0x12345678;
  gloop_val = kSentinel;
  port_val = kSentinel;
  EXPECT_EQ(port::Varint::Parse32WithLimit(
                overflow_buf, overflow_buf + sizeof(overflow_buf), &gloop_val),
            nullptr);
  EXPECT_EQ(port::internal::Varint::Parse32WithLimit(
                overflow_buf, overflow_buf + sizeof(overflow_buf), &port_val),
            nullptr);
  EXPECT_EQ(gloop_val, kSentinel);
  EXPECT_EQ(port_val, kSentinel);

  EXPECT_EQ(port::Varint::Parse32WithLimit(
                too_long_buf, too_long_buf + sizeof(too_long_buf), &gloop_val),
            nullptr);
  EXPECT_EQ(port::internal::Varint::Parse32WithLimit(
                too_long_buf, too_long_buf + sizeof(too_long_buf), &port_val),
            nullptr);
  EXPECT_EQ(gloop_val, kSentinel);
  EXPECT_EQ(port_val, kSentinel);

  for (size_t len = 0; len < 5; ++len) {
    EXPECT_EQ(port::Varint::Parse32WithLimit(too_long_buf, too_long_buf + len,
                                             &gloop_val),
              nullptr);
    EXPECT_EQ(port::internal::Varint::Parse32WithLimit(
                  too_long_buf, too_long_buf + len, &port_val),
              nullptr);
    EXPECT_EQ(gloop_val, kSentinel);
    EXPECT_EQ(port_val, kSentinel);
  }
}

}  // namespace
}  // namespace mozc::port
