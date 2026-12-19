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

#include "storage/louds/bit_vector_based_array.h"

#include <cstddef>
#include <cstdint>
#include <limits>

#include "absl/log/check.h"
#include "absl/types/span.h"
#include "base/bits.h"
#include "storage/louds/simple_succinct_bit_vector_index.h"

namespace mozc {
namespace storage {
namespace louds {
namespace {

// Select1 is not used, so cache is unnecessary.
constexpr size_t kLb0CacheSize = 1024;
constexpr size_t kLb1CacheSize = 0;

}  // namespace

bool BitVectorBasedArray::Open(absl::Span<const uint8_t> image) {
  Close();
  constexpr size_t kHeaderSize = 4 * sizeof(uint32_t);
  // Reject empty or truncated images.
  if (image.size() < kHeaderSize) {
    return false;
  }
  const uint8_t* ptr = image.data();
  const uint32_t index_length = LoadUnalignedAdvance<uint32_t>(ptr);
  const uint32_t base_length = LoadUnalignedAdvance<uint32_t>(ptr);
  const uint32_t step_length = LoadUnalignedAdvance<uint32_t>(ptr);
  const uint32_t padding = LoadUnalignedAdvance<uint32_t>(ptr);

  // SimpleSuccinctBitVectorIndex computes bit counts as `8 * length_` in `int`,
  // reads bit vectors in 4-byte words, and evaluates `chunk_size_ * 8 *
  // chunk_length` (`256 * ceil(length / 32)`) in `int` at its sentinel chunk.
  // Aligning the limit down to a 32-byte chunk boundary keeps both computations
  // strictly within `int`.
  constexpr uint32_t kMaxIndexByteLength =
      static_cast<uint32_t>((std::numeric_limits<int>::max() / 8) & ~int{31});
  const bool is_valid_index_length = index_length > 0 &&
                                     index_length <= kMaxIndexByteLength &&
                                     (index_length % sizeof(uint32_t) == 0);
  const size_t remaining_bytes = image.size() - kHeaderSize;
  if (!is_valid_index_length || padding != 0 ||
      index_length > remaining_bytes) {
    return false;
  }

  index_.Init(ptr, static_cast<int>(index_length), kLb0CacheSize,
              kLb1CacheSize);
  // Reject bit vectors without any 0-bit element delimiters.
  if (index_.GetNum0Bits() <= 0) {
    Close();
    return false;
  }
  base_length_ = base_length;
  step_length_ = step_length;
  data_ = image.subspan(kHeaderSize + index_length);
  return true;
}

void BitVectorBasedArray::Close() {
  index_.Reset();
  base_length_ = 0;
  step_length_ = 0;
  data_ = {};
}

const char* BitVectorBasedArray::Get(size_t index, size_t* length) const {
  DCHECK(length);
  const absl::Span<const uint8_t> span = GetSpan(index);
  *length = span.size();
  // Return a non-null empty string for out-of-bounds or empty spans.
  if (span.empty()) {
    return "";
  }
  return reinterpret_cast<const char*>(span.data());
}

absl::Span<const uint8_t> BitVectorBasedArray::GetSpan(size_t index) const {
  const int num_0bits = index_.GetNum0Bits();
  if (num_0bits <= 1 || index >= static_cast<size_t>(num_0bits - 1))
      [[unlikely]] {
    return {};
  }
  const size_t bit_index =
      static_cast<size_t>(index_.Select0(static_cast<int>(index + 1)));
  // Exactly index 0-bits precede bit_index, so bit_index - index 1-bits do.
  const size_t num_preceding_steps = bit_index - index;
  // Linear search for the next 0-bit (guaranteed to exist in the bit vector
  // because index + 1 < num_0bits).
  uint64_t elem_length = base_length_;
  for (int next_zero_bit = static_cast<int>(bit_index) + 1;
       index_.Get(next_zero_bit); ++next_zero_bit) {
    elem_length += step_length_;
  }
  const uint64_t data_offset =
      static_cast<uint64_t>(base_length_) * index +
      static_cast<uint64_t>(step_length_) * num_preceding_steps;
  if (data_offset > data_.size() || elem_length > data_.size() - data_offset)
      [[unlikely]] {
    return {};
  }
  return data_.subspan(static_cast<size_t>(data_offset),
                       static_cast<size_t>(elem_length));
}

}  // namespace louds
}  // namespace storage
}  // namespace mozc
