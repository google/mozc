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

#include "dictionary/system/token_array.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <string>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/bits.h"
#include "dictionary/system/token_array_builder.h"
#include "testing/gunit.h"

namespace {

using ::mozc::HostToLittle;
using ::mozc::dictionary::TokenArray;
using ::mozc::dictionary::TokenArrayBuilder;

// Converts the words to little endian in place, as they are in the image.
template <size_t N>
absl::Span<const uint8_t> AsByteSpan(uint32_t (&words)[N]) {
  for (uint32_t& word : words) {
    word = HostToLittle(word);
  }
  return absl::MakeConstSpan(reinterpret_cast<const uint8_t*>(words),
                             sizeof(words));
}

class TokenArrayTest : public ::testing::Test {};

TEST_F(TokenArrayTest, Get) {
  struct {
    const char* element;
    const size_t length;
    const char* expected_element;
    const size_t expected_length;
  } kTestData[] = {
      {"", 0, "\x00\x00\x00\x00", 4},
      {"a", 1, "a\x00\x00\x00", 4},
      {"b", 1, "b\x00\x00\x00", 4},
      {"c", 1, "c\x00\x00\x00", 4},
      {"d", 1, "d\x00\x00\x00", 4},
      {"abcdefg", 7, "abcdefg\x00", 8},
      {"mozc", 4, "mozc", 4},
      {"google-japanese-input", 21, "google-japanese-input\x00", 22},
      {"abcdefg", 7, "abcdefg\x00", 8},  // Test for storing a same element.
      {"testdata", 8, "testdata", 8},
      {"another-test-data", 17, "another-test-data\x00", 18},
  };

  TokenArrayBuilder builder;
  for (size_t i = 0; i < std::size(kTestData); ++i) {
    builder.Add(std::string(kTestData[i].element, kTestData[i].length));
  }
  builder.SetSize(4, 2);
  builder.Build();

  TokenArray array;
  ASSERT_TRUE(array.Open(builder.image()));
  for (size_t i = 0; i < std::size(kTestData); ++i) {
    size_t length;
    const char* result = array.Get(i, &length);
    EXPECT_EQ(std::string(result, length),
              std::string(kTestData[i].expected_element,
                          kTestData[i].expected_length));
    const absl::Span<const uint8_t> span = array.GetSpan(i);
    EXPECT_EQ(span.size(), kTestData[i].expected_length);
  }

  // Out-of-range element index returns an empty slice safely.
  size_t oob_length = 123;
  const char* oob_ptr = array.Get(1000, &oob_length);
  EXPECT_EQ(oob_length, 0);
  EXPECT_NE(oob_ptr, nullptr);
  EXPECT_TRUE(array.GetSpan(1000).empty());

  array.Close();
}

TEST_F(TokenArrayTest, QueriesAreSafeWhenClosedOrReopenFails) {
  const auto expect_empty_closed_state = [](const TokenArray& array) {
    size_t length = 123;
    const char* ptr = array.Get(0, &length);
    EXPECT_EQ(length, 0);
    EXPECT_NE(ptr, nullptr);
    EXPECT_TRUE(array.GetSpan(0).empty());
    EXPECT_TRUE(array.data().empty());
  };

  TokenArray array;
  expect_empty_closed_state(array);

  TokenArrayBuilder builder;
  builder.Add("mozc");
  builder.SetSize(4, 2);
  builder.Build();
  ASSERT_TRUE(array.Open(builder.image()));
  EXPECT_EQ(array.GetSpan(0).size(), 4);

  // A failed re-Open must reset previously opened spans instead of leaving
  // stale pointers behind.
  EXPECT_FALSE(array.Open(absl::string_view("short")));
  expect_empty_closed_state(array);

  ASSERT_TRUE(array.Open(builder.image()));
  EXPECT_EQ(array.GetSpan(0).size(), 4);
  array.Close();
  expect_empty_closed_state(array);
}

TEST_F(TokenArrayTest, RejectsInvalidHeaderAndElementBounds) {
  TokenArray array;
  EXPECT_FALSE(array.Open(absl::string_view()));
  EXPECT_FALSE(array.Open(absl::Span<const uint8_t>()));

  alignas(uint32_t) uint32_t short_buf[3] = {4, 4, 2};
  EXPECT_FALSE(array.Open(AsByteSpan(short_buf)));

  // A 15-byte prefix of an otherwise valid image must be rejected before
  // reading the 16-byte header.
  alignas(uint32_t) uint32_t truncated_header[5] = {4, 4, 2, 0, 0x00u};
  EXPECT_FALSE(array.Open(AsByteSpan(truncated_header).first(15)));

  // index_length exceeds remaining_bytes (both large and off-by-1).
  {
    alignas(uint32_t) uint32_t raw[8] = {0x2000, 4, 1, 0};
    EXPECT_FALSE(array.Open(AsByteSpan(raw)));

    alignas(uint32_t) uint32_t off_by_one[5] = {4, 4, 1, 0, 0};
    EXPECT_FALSE(array.Open(AsByteSpan(off_by_one).first(19)));

    // Exact header + index length with zero trailing payload bytes succeeds.
    alignas(uint32_t) uint32_t exact_index[5] = {4, 0, 0, 0, 0x00u};
    EXPECT_TRUE(array.Open(AsByteSpan(exact_index)));
    EXPECT_TRUE(array.data().empty());
  }

  // Zero, negative narrowed fields, sentinel chunk overflow, non-zero padding,
  // or unaligned index_length.
  {
    alignas(uint32_t) uint32_t zero_idx[5] = {0, 4, 1, 0, 0};
    EXPECT_FALSE(array.Open(AsByteSpan(zero_idx)));

    alignas(uint32_t) uint32_t neg_len[8] = {0x80000000u, 4, 1, 0};
    EXPECT_FALSE(array.Open(AsByteSpan(neg_len)));

    constexpr uint32_t kOverMaxIndexBytes = static_cast<uint32_t>(
        ((std::numeric_limits<int>::max() / 8) & ~int{31}) + 4);
    alignas(uint32_t) uint32_t over_max[5] = {kOverMaxIndexBytes, 4, 1, 0, 0};
    EXPECT_FALSE(array.Open(AsByteSpan(over_max)));

    alignas(uint32_t) uint32_t bad_pad[8] = {4, 4, 1, 1};
    EXPECT_FALSE(array.Open(AsByteSpan(bad_pad)));

    alignas(uint32_t) uint32_t unaligned_idx[16] = {33, 4, 1, 0};
    EXPECT_FALSE(array.Open(AsByteSpan(unaligned_idx)));
  }

  // Bit vector with zero 0-bits (all 1s) is rejected.
  {
    alignas(uint32_t) uint32_t all_ones[5] = {4, 4, 1, 0, 0xffffffffu};
    EXPECT_FALSE(array.Open(AsByteSpan(all_ones)));
  }

  // Header passes Open(), but base_length exceeds remaining payload bytes.
  {
    alignas(uint32_t) uint32_t truncated_payload[6] = {
        4,      // index_length = 4 bytes
        4096,   // base_length = 4096 bytes (exceeds 4-byte payload)
        2,      // step_length
        0,      // padding
        0x00u,  // 32 0-bits (element 0 + sentinel)
        0xdeadbeefu,
    };
    ASSERT_TRUE(array.Open(AsByteSpan(truncated_payload)));
    size_t length = 999;
    const char* ptr = array.Get(0, &length);
    EXPECT_EQ(length, 0);
    EXPECT_NE(ptr, nullptr);
    EXPECT_TRUE(array.GetSpan(0).empty());
  }
}

TEST_F(TokenArrayTest, OpenResetsStateOnFailure) {
  TokenArray array;
  EXPECT_TRUE(array.GetSpan(0).empty());
  EXPECT_TRUE(array.data().empty());

  TokenArrayBuilder builder;
  builder.Add("mozc");
  builder.SetSize(4, 2);
  builder.Build();
  ASSERT_TRUE(array.Open(builder.image()));
  EXPECT_EQ(array.GetSpan(0).size(), 4);

  // A failed re-Open must reset previously opened spans instead of leaving
  // stale pointers behind.
  EXPECT_FALSE(array.Open(absl::string_view("short")));
  EXPECT_TRUE(array.GetSpan(0).empty());
  EXPECT_TRUE(array.data().empty());

  // A bit vector with only a sentinel 0-bit has 0 elements.
  alignas(uint32_t) uint32_t single_zero[6] = {
      4, 4, 2, 0, 0xfffffffeu, 0xdeadbeefu,
  };
  ASSERT_TRUE(array.Open(AsByteSpan(single_zero)));
  EXPECT_TRUE(array.GetSpan(0).empty());

  array.Close();
  EXPECT_TRUE(array.GetSpan(0).empty());
  EXPECT_TRUE(array.data().empty());
}
}  // namespace
