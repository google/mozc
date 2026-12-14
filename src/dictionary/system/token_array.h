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

#ifndef MOZC_DICTIONARY_SYSTEM_TOKEN_ARRAY_H_
#define MOZC_DICTIONARY_SYSTEM_TOKEN_ARRAY_H_

#include <cstddef>
#include <cstdint>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "storage/louds/simple_succinct_bit_vector_index.h"

namespace mozc {
namespace dictionary {

// Implementation of an array of variable length of data by using bit vector
// supporting Select operations.
class TokenArray {
 public:
  TokenArray() = default;
  TokenArray(const TokenArray&) = delete;
  TokenArray& operator=(const TokenArray&) = delete;

  bool Open(absl::Span<const uint8_t> image);
  bool Open(absl::string_view image) {
    return Open(absl::MakeConstSpan(
        reinterpret_cast<const uint8_t*>(image.data()), image.size()));
  }
  void Close();

  // Returns a pointer to the element and its length. Returns ("", *length = 0)
  // if |index| or the computed element range is out of bounds.
  // Note: the result may contain '\0' chars, or may NOT be '\0'-terminated.
  const char* Get(size_t index, size_t* length) const;

  // Returns the element slice as a byte span, or an empty span if |index| or
  // the computed element range is out of bounds.
  absl::Span<const uint8_t> GetSpan(size_t index) const;

  // Returns the backing payload byte span following the bit-vector index.
  absl::Span<const uint8_t> data() const { return data_; }

 private:
  storage::louds::SimpleSuccinctBitVectorIndex index_;
  uint32_t base_length_ = 0;
  uint32_t step_length_ = 0;
  absl::Span<const uint8_t> data_;
};

}  // namespace dictionary
}  // namespace mozc

#endif  // MOZC_DICTIONARY_SYSTEM_TOKEN_ARRAY_H_
