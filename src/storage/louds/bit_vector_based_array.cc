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

void BitVectorBasedArray::Open(absl::Span<const uint8_t> image) {
  constexpr size_t kHeaderSize = 4 * sizeof(uint32_t);
  const uint8_t* ptr = image.data();
  const uint32_t index_length = LoadUnalignedAdvance<uint32_t>(ptr);
  const uint32_t base_length = LoadUnalignedAdvance<uint32_t>(ptr);
  const uint32_t step_length = LoadUnalignedAdvance<uint32_t>(ptr);
  // Check 0 padding.
  CHECK_EQ(LoadUnalignedAdvance<uint32_t>(ptr), 0);

  index_.Init(ptr, static_cast<int>(index_length), kLb0CacheSize,
              kLb1CacheSize);
  base_length_ = static_cast<size_t>(base_length);
  step_length_ = static_cast<size_t>(step_length);
  data_ = image.subspan(kHeaderSize + static_cast<size_t>(index_length));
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
  return reinterpret_cast<const char*>(span.data());
}

absl::Span<const uint8_t> BitVectorBasedArray::GetSpan(size_t index) const {
  const size_t bit_index = index_.Select0(index + 1);
  // Exactly index 0-bits precede bit_index, so bit_index - index 1-bits do.
  const size_t num_preceding_steps = bit_index - index;
  const size_t data_index =
      base_length_ * index + step_length_ * num_preceding_steps;
  // Linear search.
  size_t i = bit_index + 1;
  while (index_.Get(i)) {
    ++i;
  }
  const size_t elem_length = base_length_ + step_length_ * (i - bit_index - 1);
  return data_.subspan(data_index, elem_length);
}

}  // namespace louds
}  // namespace storage
}  // namespace mozc
