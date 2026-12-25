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

#ifndef MOZC_DICTIONARY_SYSTEM_TOKEN_DECODE_ITERATOR_H_
#define MOZC_DICTIONARY_SYSTEM_TOKEN_DECODE_ITERATOR_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/bits.h"
#include "base/japanese_util.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/system/codec.h"
#include "dictionary/system/words_info.h"
#include "storage/louds/louds_trie.h"

namespace mozc {
namespace dictionary {

class TokenDecodeIterator {
 public:
  TokenDecodeIterator(const TokenDecodeIterator&) = delete;
  TokenDecodeIterator& operator=(const TokenDecodeIterator&) = delete;
  TokenDecodeIterator(const SystemDictionaryCodec& codec,
                      const storage::louds::LoudsTrie& value_trie,
                      absl::Span<const uint32_t> frequent_pos,
                      absl::string_view key, absl::Span<const uint8_t> data);
  ~TokenDecodeIterator() = default;

  const TokenInfo& Get() const { return token_info_; }
  bool Done() const { return state_ == DONE; }
  void Next();

 private:
  enum State {
    HAS_NEXT,
    LAST_TOKEN,
    DONE,
  };

  void NextInternal();

  std::string LookupValue(int id) const {
    char buffer[storage::louds::LoudsTrie::kMaxDepth + 1];
    const absl::string_view encoded_value =
        value_trie_.RestoreKeyString(id, buffer);
    return codec_.DecodeValue(encoded_value);
  }

  const SystemDictionaryCodec& codec_;
  const storage::louds::LoudsTrie& value_trie_;
  absl::Span<const uint32_t> frequent_pos_;

  const absl::string_view key_;
  // Katakana key will be lazily initialized.
  std::string key_katakana_;

  State state_;
  absl::Span<const uint8_t> data_;

  TokenInfo token_info_;
  Token token_;
};

// Implementation is inlined for performance.

inline TokenDecodeIterator::TokenDecodeIterator(
    const SystemDictionaryCodec& codec,
    const storage::louds::LoudsTrie& value_trie,
    absl::Span<const uint32_t> frequent_pos, absl::string_view key,
    absl::Span<const uint8_t> data)
    : codec_(codec),
      value_trie_(value_trie),
      frequent_pos_(frequent_pos),
      key_(key),
      state_(HAS_NEXT),
      data_(data),
      token_info_(nullptr) {
  token_.key.assign(key.data(), key.size());
  NextInternal();
}

inline void TokenDecodeIterator::Next() {
  DCHECK_NE(state_, DONE);
  // Fail-closed guard for release builds if a caller advances past DONE.
  if (state_ == DONE) {
    return;
  }
  if (state_ == LAST_TOKEN) {
    state_ = DONE;
    return;
  }
  NextInternal();
}

inline void TokenDecodeIterator::NextInternal() {
  // Guard against empty token spans from malformed or out-of-bounds lookups.
  if (data_.empty()) {
    DLOG(FATAL) << "Empty token span in TokenDecodeIterator";
    state_ = DONE;
    return;
  }
  // Reset token_info with preserving some needed info in previous token.
  const int prev_id_in_value_trie = token_info_.id_in_value_trie;
  token_info_.Clear();
  token_info_.token = &token_;

  // Do not clear key in token.
  token_info_.token->attributes = Token::NONE;

  // This implementation is depending on the internal behavior of DecodeToken
  // especially which fields are updated or not. Important fields are:
  // Token::key, Token::value : key and value are never updated.
  // Token::cost : always updated.
  // Token::lid, Token::rid : updated iff the pos_type is neither
  //   FREQUENT_POS nor SAME_AS_PREV_POS.
  // Token::attributes : updated iff the value is SPELLING_COLLECTION.
  // TokenInfo::id_in_value_trie : updated iff the value_type is
  //   DEFAULT_VALUE.
  // Thus, by not-reseting Token instance intentionally, we can skip most
  //   SAME_AS_PREV operations.
  // The exception is Token::attributes. It is not-always set, so we need
  // reset it everytime.
  // This kind of structure should be packed in the codec or some
  // related but new class.
  size_t read_bytes = 0;
  const bool has_more = codec_.DecodeToken(data_, token_info_, read_bytes);
  // Stop if DecodeToken failed on malformed data (read_bytes == 0, already
  // logged by DecodeToken) or reported more bytes than remain.
  if (read_bytes == 0 || read_bytes > data_.size()) {
    if (read_bytes > data_.size()) {
      DLOG(FATAL) << "Decoded token exceeds remaining span: read_bytes="
                  << read_bytes << " size=" << data_.size();
    }
    state_ = DONE;
    return;
  }
  data_.remove_prefix(read_bytes);
  if (!has_more) {
    state_ = LAST_TOKEN;
  } else if (data_.empty()) {
    // Guard against malformed token streams missing kLastTokenFlag at span end.
    DLOG(FATAL) << "Encoded token stream ended without kLastTokenFlag";
    state_ = LAST_TOKEN;
  }

  // Fill remaining values.
  switch (token_info_.value_type) {
    case TokenInfo::DEFAULT_VALUE: {
      token_.value = LookupValue(token_info_.id_in_value_trie);
      break;
    }
    case TokenInfo::SAME_AS_PREV_VALUE: {
      // Guard against malformed token streams where the first token uses
      // SAME_AS_PREV_VALUE without a preceding value_trie_ entry.
      if (prev_id_in_value_trie < 0) {
        DLOG(FATAL) << "SAME_AS_PREV_VALUE without preceding value_trie_ ID";
        state_ = DONE;
        return;
      }
      token_info_.id_in_value_trie = prev_id_in_value_trie;
      // We can keep the current value here.
      break;
    }
    case TokenInfo::AS_IS_HIRAGANA: {
      token_.value = token_.key;
      break;
    }
    case TokenInfo::AS_IS_KATAKANA: {
      if (!key_.empty() && key_katakana_.empty()) {
        key_katakana_ = japanese_util::HiraganaToKatakana(key_);
      }
      token_.value = key_katakana_;
      break;
    }
    default: {
      // Guard against corrupted value_type values outside the enum.
      DLOG(FATAL) << "unknown value_type: " << token_info_.value_type;
      state_ = DONE;
      return;
    }
  }

  if (token_info_.accent_encoding_type == TokenInfo::EMBEDDED_IN_TOKEN) {
    absl::StrAppend(&token_.value, "_", token_info_.accent_type);
  }

  if (token_info_.pos_type == TokenInfo::FREQUENT_POS) {
    // Guard against malformed frequent_pos indices exceeding the table bounds.
    if (token_info_.id_in_frequent_pos_map < 0 ||
        static_cast<size_t>(token_info_.id_in_frequent_pos_map) >=
            frequent_pos_.size()) {
      DLOG(FATAL) << "Out-of-bounds frequent_pos index: id="
                  << token_info_.id_in_frequent_pos_map
                  << " size=" << frequent_pos_.size();
      state_ = DONE;
      return;
    }
    const uint32_t pos =
        LittleToHost(frequent_pos_[token_info_.id_in_frequent_pos_map]);
    token_.lid = pos >> 16;
    token_.rid = pos & 0xffff;
  }
}

}  // namespace dictionary
}  // namespace mozc

#endif  // MOZC_DICTIONARY_SYSTEM_TOKEN_DECODE_ITERATOR_H_
