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

#ifndef MOZC_DICTIONARY_SYSTEM_CODEC_H_
#define MOZC_DICTIONARY_SYSTEM_CODEC_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"

namespace mozc {
namespace dictionary {

struct TokenInfo;

class SystemDictionaryCodec {
 public:
  SystemDictionaryCodec() = default;
  ~SystemDictionaryCodec() = default;

  // Return section name for key trie
  absl::string_view GetSectionNameForKey() const;

  // Return section name for value trie
  absl::string_view GetSectionNameForValue() const;

  // Return section name for tokens array
  absl::string_view GetSectionNameForTokens() const;

  // Return section name for frequent pos map
  absl::string_view GetSectionNameForPos() const;

  // Compresses key string into small bytes.
  std::string EncodeKey(absl::string_view src) const;

  // Decompress key string
  std::string DecodeKey(absl::string_view src) const;

  // Returns the length of encoded key string.
  size_t GetEncodedKeyLength(absl::string_view src) const;

  // Returns the length of decoded key string.
  size_t GetDecodedKeyLength(absl::string_view src) const;

  // Compresses value string into small bytes.
  std::string EncodeValue(absl::string_view src) const;

  // Decompress value string
  std::string DecodeValue(absl::string_view src) const;

  // Compress tokens
  std::string EncodeTokens(absl::Span<const TokenInfo> tokens) const;

  // Decompresses a token. Returns false and sets read_bytes = 0 if |data| does
  // not contain enough bytes for the encoded token; otherwise sets read_bytes
  // to the consumed byte length and returns false iff this token is the last
  // token for the key.
  bool DecodeToken(absl::Span<const uint8_t> data, TokenInfo& token_info,
                   size_t& read_bytes) const;

  // Reads a token for reverse lookup. If the token has a value id, assigns it
  // to value_id; otherwise assigns -1. Returns false if |data| is truncated
  // (read_bytes = 0) or if the token is the last token for a certain key.
  bool ReadTokenForReverseLookup(absl::Span<const uint8_t> data, int& value_id,
                                 size_t& read_bytes) const;

  uint8_t GetTokensTerminationFlag() const;

 private:
  std::string EncodeToken(absl::Span<const TokenInfo> tokens, int index) const;
};

}  // namespace dictionary
}  // namespace mozc

#endif  // MOZC_DICTIONARY_SYSTEM_CODEC_H_
