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

#include "dictionary/system/codec.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/util.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/system/words_info.h"

namespace mozc {
namespace dictionary {
namespace {

//// Constants for section name ////
constexpr absl::string_view kKeySectionName = "k";
constexpr absl::string_view kValueSectionName = "v";
constexpr absl::string_view kTokensSectionName = "t";
constexpr absl::string_view kPosSectionName = "p";

//// Constants for validation ////
// 12 bits
constexpr int kPosMax = 0x0fff;
// 15 bits
constexpr int kCostMax = 0x7fff;
// 22 bits
constexpr int kValueTrieIdMax = 0x3fffff;

//// Constants for value ////
// Unused for now.
// We are using from 0x00~0xfa for the Kanji, Hiragana and Katakana.
// Please see the comments for EncodeValue for details.
// const uint8_t kValueCharMarkReserved = 0xfb;
// ASCII character.
constexpr uint8_t kValueCharMarkAscii = 0xfc;
// UCS4 character 0x??00.
constexpr uint8_t kValueCharMarkXX00 = 0xfd;
// This UCS4 character is neither Hiragana nor above 2 patterns 0x????
constexpr uint8_t kValueCharMarkOtherUcs2 = 0xfe;

// UCS4 character 0x00?????? (beyond UCS2 range)
// UCS4 characters never exceed 10FFFF. (three 8bits, A-B-C).
// For left most 8bits A, we will use upper 2bits for the flag
// that indicating whether B and C is 0 or not.
constexpr uint8_t kValueCharMarkCodepoint = 0xff;
constexpr uint8_t kValueCharMarkCodepointMiddle0 = 0x80;
constexpr uint8_t kValueCharMarkCodepointRight0 = 0x40;
constexpr uint8_t kValueCharMarkCodepointLeftMask = 0x1f;

// character code related constants
constexpr int kValueKanjiOffset = 0x01;
constexpr int kValueHiraganaOffset = 0x4b;
constexpr int kValueKatakanaOffset = 0x9f;

//// Cost encoding flag ////
constexpr uint8_t kSmallCostFlag = 0x80;
constexpr uint8_t kSmallCostMask = 0x7f;

//// Flags for token ////
constexpr uint8_t kTokenTerminationFlag = 0xff;
// Note that the flag for the first token for a certain key cannot be 0xff.
// First token cannot be kSameAsPrevValueFlag(0x33) nor kSameAsPrevPosFlag(0x0c)

// 7 kLastTokenFlag
// 6  <id encoding>
// below bits will be used for upper 6 bits of token value
// when CRAM_VALUE_FLAG is set.
// 5    <reserved(unused)>
// 4     kSpellingCorrectionFlag
// 3      <pos encoding(high)>
// 2       <pos encoding(low)>
// 1        <value encoding(high)>
// 0         <value encoding(low)>

//// Value encoding flag ////
// There are 4 mutually exclusive cases
//  1) Same as index hiragana key
//  2) Value is katakana
//  3) Same as previous token
//  4) Others. We have to store the value
constexpr uint8_t kValueTypeFlagMask = 0x03;
// Same as index hiragana word
constexpr uint8_t kAsIsHiraganaValueFlag = 0x01;
// Same as index katakana word
constexpr uint8_t kAsIsKatakanaValueFlag = 0x2;
// has same word
constexpr uint8_t kSameAsPrevValueFlag = 0x03;
// other cases
constexpr uint8_t kNormalValueFlag = 0x00;

//// Pos encoding flag ////
// There are 4 mutually exclusive cases
//  1) Same pos with previous token
//  2) Not same, frequent 1 byte pos
//  3) Not same, full_pos but lid==rid, 2 byte
//  4) Not same, full_pos 4 byte (no flag for this)
constexpr uint8_t kPosTypeFlagMask = 0x0c;
// Pos(left/right ID) is coded into 3 bytes
// Note that lid/rid is less than 12 bits
// We need 24 bits (= 3 bytes) to store full pos.
constexpr uint8_t kFullPosFlag = 0x04;
// lid == rid 8 bits
constexpr uint8_t kMonoPosFlag = 0x08;
// has same left/right id as previous token
constexpr uint8_t kSameAsPrevPosFlag = 0x0c;
// frequent
constexpr uint8_t kFrequentPosFlag = 0x00;

//// Spelling Correction flag ////
constexpr uint8_t kSpellingCorrectionFlag = 0x10;

//// Reverved ////
// You can use one more flag!
// constexpr int kReservedFlag = 0x20;

//// Id encoding flag ////
// According to lower 6 bits of flags there are 2 patterns.
//  1) lower 6 bits are used.
//   - Store an id in a trie use 3 bytes
//  2) lower 6 bits are not used.
//   - Set CRAM_VALUE_FLAGS and use lower 6 bits.
//     We need another 2 bytes to store the id in the trie.
//     Note that we are assuming each id in the trie is less than 22 bits.
// Lower 6 bits of flags field are used to store upper part of id
// in value trie.
constexpr uint8_t kCrammedIDFlag = 0x40;
// Mask to cover upper valid 2bits when kCrammedIDFlag is used
constexpr uint8_t kUpperFlagsMask = 0xc0;
// Mask to get upper 6bits from flags value
constexpr uint8_t kUpperCrammedIDMask = 0x3f;

//// Last token flag ////
// This token is last token for a index word
constexpr uint8_t kLastTokenFlag = 0x80;

// Swap the area for Hiragana, prolonged sound mark and middle dot with
// the one for control codes and alphabets.
//
// U+3041 - U+305F ("ぁ" - "た") <=> U+0001 - U+001F
// U+3060 - U+3095 ("だ" - "ゕ") <=> U+0040 - U+0075
// U+30FB - U+30FC ("・" - "ー") <=> U+0076 - U+0077
//
// U+0020 - U+003F are left intact to represent numbers and hyphen in 1 byte.
std::string EncodeDecodeKeyImpl(absl::string_view src) {
  std::string dst;
  for (ConstChar32Iterator iter(src); !iter.Done(); iter.Next()) {
    static_assert(sizeof(uint32_t) == sizeof(char32_t),
                  "char32 must be 32-bit integer size.");
    uint32_t code = iter.Get();
    int32_t offset = 0;
    if ((code >= 0x0001 && code <= 0x001f) ||
        (code >= 0x3041 && code <= 0x305f)) {
      offset = 0x3041 - 0x0001;
    } else if ((code >= 0x0040 && code <= 0x0075) ||
               (code >= 0x3060 && code <= 0x3095)) {
      offset = 0x3060 - 0x0040;
    } else if ((code >= 0x0076 && code <= 0x0077) ||
               (code >= 0x30FB && code <= 0x30FC)) {
      offset = 0x30FB - 0x0076;
    }
    if (code < 0x80) {
      code += offset;
    } else {
      code -= offset;
    }
    // Guard against NUL bytes from malformed key_trie_ data or caller input.
    if (code == 0) {
      DLOG(FATAL) << "Unexpected NUL codepoint in dictionary key";
      continue;
    }
    Util::CodepointToUtf8Append(code, &dst);
  }
  return dst;
}

size_t GetEncodedDecodedKeyLengthImpl(absl::string_view src) {
  size_t size = src.size();
  for (ConstChar32Iterator iter(src); !iter.Done(); iter.Next()) {
    static_assert(sizeof(uint32_t) == sizeof(char32_t),
                  "char32 must be 32-bit integer size.");
    uint32_t code = iter.Get();
    if ((code >= 0x3041 && code <= 0x3095) ||
        (code >= 0x30FB && code <= 0x30FC)) {
      // This code point takes three bytes in UTF-8 encoding,
      // and will be swapped with a code point which takes one byte in UTF-8
      // encoding.
      size -= 2;
      continue;
    }
    if ((code >= 0x0001 && code <= 0x001F) ||
        (code >= 0x0040 && code <= 0x0077)) {
      // Vice versa on above.
      size += 2;
      continue;
    }
  }
  return size;
}

uint8_t GetFlagForPos(const TokenInfo& token_info, const Token* token) {
  CHECK(token);
  const uint16_t lid = token->lid;
  const uint16_t rid = token->rid;
  if (lid > kPosMax || rid > kPosMax) {
    // We can use LOG(FATAL) here, as this code runs in dictionary_builder.
    LOG(FATAL) << "Too large pos id: lid " << lid << ", rid " << rid;
  }

  if (token_info.pos_type == TokenInfo::FREQUENT_POS) {
    return kFrequentPosFlag;
  } else if (token_info.pos_type == TokenInfo::SAME_AS_PREV_POS) {
    return kSameAsPrevPosFlag;
  } else if (lid == rid) {
    return kMonoPosFlag;
  } else {
    return kFullPosFlag;
  }
}

uint8_t GetFlagForValue(const TokenInfo& token_info, const Token* token) {
  CHECK(token);
  if (token_info.value_type == TokenInfo::SAME_AS_PREV_VALUE) {
    return kSameAsPrevValueFlag;
  } else if (token_info.value_type == TokenInfo::AS_IS_HIRAGANA) {
    return kAsIsHiraganaValueFlag;
  } else if (token_info.value_type == TokenInfo::AS_IS_KATAKANA) {
    return kAsIsKatakanaValueFlag;
  } else {
    return kNormalValueFlag;
  }
}

// Return flags for token
uint8_t GetFlagsForToken(absl::Span<const TokenInfo> tokens, int index) {
  // Determines the flags for this token.
  uint8_t flags = 0;
  if (index == tokens.size() - 1) {
    flags |= kLastTokenFlag;
  }

  const TokenInfo& token_info = tokens[index];
  const Token* token = token_info.token;

  // Special treatment for spelling correction.
  if (token->attributes & Token::READING_CORRECTION) {
    flags |= kSpellingCorrectionFlag;
  }

  // Pos flag
  flags |= GetFlagForPos(token_info, token);

  if (index == 0) {
    CHECK_NE(flags & kPosTypeFlagMask, kSameAsPrevPosFlag)
        << "First token cannot become the SameAsPrevPos.";
  }

  // Value flag
  flags |= GetFlagForValue(token_info, token);
  if (index == 0) {
    CHECK_NE(flags & kValueTypeFlagMask, kSameAsPrevValueFlag)
        << "First token cannot become the SameAsPrevValue.";
  }

  if ((flags & kUpperCrammedIDMask) == 0) {
    // Lower 6bits are available. Use it for value trie id.
    flags |= kCrammedIDFlag;
  }
  return flags;
}

void EncodeCost(const TokenInfo& token_info, uint8_t* dst, int* offset) {
  const Token* token = token_info.token;
  CHECK_LE(token->cost, kCostMax) << "Assuming cost is within 15bits.";
  if (token_info.cost_type == TokenInfo::CAN_USE_SMALL_ENCODING) {
    dst[*offset] = (token->cost >> 8) | kSmallCostFlag;
    *offset += 1;
  } else {
    dst[*offset] = token->cost >> 8;
    dst[*offset + 1] = token->cost & 0xff;
    *offset += 2;
  }
}

void EncodePos(const TokenInfo& token_info, uint8_t flags, uint8_t* dst,
               int* offset) {
  const uint8_t pos_flag = flags & kPosTypeFlagMask;
  const Token* token = token_info.token;
  const uint16_t lid = token->lid;
  const uint16_t rid = token->rid;
  switch (pos_flag) {
    case kFullPosFlag: {
      // 3 bytes
      dst[*offset] = (lid & 255);
      dst[*offset + 1] = ((rid << 4) & 255) | (lid >> 8);
      dst[*offset + 2] = (rid >> 4) & 255;
      *offset += 3;
      break;
    }
    case kMonoPosFlag: {
      // 2 bytes
      dst[*offset] = (lid & 255);
      dst[*offset + 1] = (lid >> 8);
      *offset += 2;
      break;
    }
    case kFrequentPosFlag: {
      // Frequent 1 byte pos.
      const int id = token_info.id_in_frequent_pos_map;
      CHECK_GE(id, 0);
      dst[*offset] = id;
      *offset += 1;
      break;
    }
    case kSameAsPrevPosFlag: {
      break;
    }
    default: {
      // We can use LOG(FATAL) here. This code runs in dictionary_builder.
      LOG(FATAL) << "Should not come here";
      break;
    }
  }
}

void EncodeValueInfo(const TokenInfo& token_info, uint8_t flags, uint8_t* dst,
                     int* offset) {
  const uint8_t value_type_flag = flags & kValueTypeFlagMask;
  if (value_type_flag != kNormalValueFlag) {
    // No need to store id for word trie
    return;
  }
  const uint32_t id = token_info.id_in_value_trie;
  if (id > kValueTrieIdMax) {  // 22 bits
    // We can use LOG(FATAL) here.
    LOG(FATAL) << "Too large word trie (should be less than 2^22)\t" << id;
  }

  if (flags & kCrammedIDFlag) {
    dst[*offset] = id & 255;
    dst[*offset + 1] = (id >> 8) & 255;
    // Uses lower 6 bits of flags.
    dst[0] |= (id >> 16) & kUpperCrammedIDMask;
    *offset += 2;
  } else {
    dst[*offset] = id & 255;
    dst[*offset + 1] = (id >> 8) & 255;
    dst[*offset + 2] = (id >> 16) & 255;
    *offset += 3;
  }
}

uint8_t ReadFlags(uint8_t val) {
  uint8_t ret = val;
  if (ret & kCrammedIDFlag) {
    ret &= kUpperFlagsMask;
  }
  return ret;
}

constexpr size_t kMinEncodedTokenBytes = 2;
constexpr size_t kMaxEncodedTokenBytes = 9;

// Byte length of the POS field indexed by (flags & kPosTypeFlagMask) >> 2.
constexpr uint8_t kPosEncodedBytes[4] = {1, 3, 2, 0};
static_assert((kFrequentPosFlag >> 2) == 0);
static_assert((kFullPosFlag >> 2) == 1);
static_assert((kMonoPosFlag >> 2) == 2);
static_assert((kSameAsPrevPosFlag >> 2) == 3);

size_t GetPosEncodedBytes(uint8_t flags) {
  return kPosEncodedBytes[(flags & kPosTypeFlagMask) >> 2];
}

size_t GetValueEncodedBytes(uint8_t flags) {
  if ((flags & kValueTypeFlagMask) == kNormalValueFlag) {
    return (flags & kCrammedIDFlag) ? 2 : 3;
  }
  return 0;
}

// Validates that `[p, end)` contains at least `needed` bytes for a multi-byte
// encoded value entry. Fails loudly via DLOG(FATAL) on truncated malformed
// value_trie_ data in debug builds and fails closed in release builds.
inline bool HasEncodedValueBytes(const uint8_t* p, const uint8_t* end,
                                 size_t needed) {
  if (static_cast<size_t>(end - p) < needed) {
    DLOG(FATAL) << "Truncated encoded value: remaining=" << (end - p)
                << " needed=" << needed;
    return false;
  }
  return true;
}

// Decodes a `kValueCharMarkCodepoint` sequence starting at `p`, advancing `p`
// and storing the decoded codepoint in `c`. Returns false on truncated
// malformed `value_trie_` data.
inline bool DecodeCodepointValue(const uint8_t*& p, const uint8_t* end,
                                 int& c) {
  if (!HasEncodedValueBytes(p, end, 2)) {
    return false;
  }
  const size_t needed = 2 + ((p[1] & kValueCharMarkCodepointMiddle0) ? 0 : 1) +
                        ((p[1] & kValueCharMarkCodepointRight0) ? 0 : 1);
  if (!HasEncodedValueBytes(p, end, needed)) {
    return false;
  }
  c = ((p[1] & kValueCharMarkCodepointLeftMask) << 16);
  int pos = 2;
  if (!(p[1] & kValueCharMarkCodepointMiddle0)) {
    c += (p[pos++] << 8);
  }
  if (!(p[1] & kValueCharMarkCodepointRight0)) {
    c += p[pos++];
  }
  p += pos;
  return true;
}

// Validates that `data` (already checked for `>= kMinEncodedTokenBytes`) holds
// a complete encoded token, given the byte offset of the cost field
// (`cost_offset`) and the combined POS + value byte length (`extra_bytes`).
inline bool HasValidEncodedTokenBounds(absl::Span<const uint8_t> data,
                                       size_t cost_offset, size_t extra_bytes) {
  const size_t size = data.size();
  if (size >= kMaxEncodedTokenBytes) {
    return true;
  }
  if (size <= cost_offset) {
    DLOG(FATAL) << "Truncated encoded token before cost: size=" << size
                << " cost_offset=" << cost_offset;
    return false;
  }
  const size_t cost_bytes = (data[cost_offset] & kSmallCostFlag) ? 1 : 2;
  const size_t total_bytes = 1 + cost_bytes + extra_bytes;
  if (size < total_bytes) {
    DLOG(FATAL) << "Truncated encoded token: size=" << size
                << " total_bytes=" << total_bytes;
    return false;
  }
  return true;
}

void DecodeCost(absl::Span<const uint8_t> data, TokenInfo& token_info,
                size_t& offset) {
  DCHECK(token_info.token);
  // `DecodeToken` validated the full token length; index via `data.data()` to
  // avoid redundant `absl::Span::operator[]` hardening checks.
  const uint8_t* ptr = data.data();
  DCHECK_LT(offset, data.size());
  if (ptr[offset] & kSmallCostFlag) {
    token_info.token->cost = ((ptr[offset] & kSmallCostMask) << 8);
    offset += 1;
  } else {
    DCHECK_LT(offset + 1, data.size());
    token_info.token->cost = (ptr[offset] << 8);
    token_info.token->cost += ptr[offset + 1];
    offset += 2;
  }
}

void DecodePos(absl::Span<const uint8_t> data, uint8_t flags,
               TokenInfo& token_info, size_t& offset) {
  DCHECK(token_info.token);
  // `DecodeToken` validated the full token length; index via `data.data()` to
  // avoid redundant `absl::Span::operator[]` hardening checks.
  const uint8_t* ptr = data.data();
  const uint8_t pos_flag = (flags & kPosTypeFlagMask);
  Token* token = token_info.token;
  switch (pos_flag) {
    case kFrequentPosFlag: {
      DCHECK_LT(offset, data.size());
      const int pos_id = ptr[offset];
      token_info.pos_type = TokenInfo::FREQUENT_POS;
      token_info.id_in_frequent_pos_map = pos_id;
      offset += 1;
      break;
    }
    case kSameAsPrevPosFlag: {
      token_info.pos_type = TokenInfo::SAME_AS_PREV_POS;
      break;
    }
    case kMonoPosFlag: {
      DCHECK_LT(offset + 1, data.size());
      const uint16_t id = ((ptr[offset + 1] << 8) | ptr[offset]);
      token->lid = id;
      token->rid = id;
      offset += 2;
      break;
    }
    case kFullPosFlag: {
      DCHECK_LT(offset + 2, data.size());
      token->lid = ptr[offset];
      token->lid += ((ptr[offset + 1] & 0x0f) << 8);
      token->rid = (ptr[offset + 1] >> 4);
      token->rid += (ptr[offset + 2] << 4);
      offset += 3;
      break;
    }
    default: {
      DLOG(FATAL) << "should never come here";
      break;
    }
  }
}

void DecodeValueInfo(absl::Span<const uint8_t> data, uint8_t flags,
                     TokenInfo& token_info, size_t& offset) {
  // `DecodeToken` validated the full token length; index via `data.data()` to
  // avoid redundant `absl::Span::operator[]` hardening checks.
  const uint8_t* ptr = data.data();
  const uint8_t value_flag = (flags & kValueTypeFlagMask);
  switch (value_flag) {
    case kAsIsHiraganaValueFlag: {
      token_info.value_type = TokenInfo::AS_IS_HIRAGANA;
      break;
    }
    case kAsIsKatakanaValueFlag: {
      token_info.value_type = TokenInfo::AS_IS_KATAKANA;
      break;
    }
    case kSameAsPrevValueFlag: {
      token_info.value_type = TokenInfo::SAME_AS_PREV_VALUE;
      break;
    }
    case kNormalValueFlag: {
      token_info.value_type = TokenInfo::DEFAULT_VALUE;
      DCHECK_LT(offset + 1, data.size());
      uint32_t id = ((ptr[offset + 1] << 8) | ptr[offset]);
      if (flags & kCrammedIDFlag) {
        id |= ((ptr[0] & kUpperCrammedIDMask) << 16);
        offset += 2;
      } else {
        DCHECK_LT(offset + 2, data.size());
        id |= (ptr[offset + 2] << 16);
        offset += 3;
      }
      token_info.id_in_value_trie = id;
      break;
    }
    default: {
      DLOG(FATAL) << "should never come here";
      break;
    }
  }
}

// Reads the value ID for reverse conversion. Returns false if |data| does not
// contain enough bytes through the value field.
bool ReadValueInfo(absl::Span<const uint8_t> data, uint8_t flags, int& value_id,
                   size_t& offset) {
  const uint8_t value_flag = (flags & kValueTypeFlagMask);
  if (value_flag == kNormalValueFlag) {
    const size_t value_bytes = (flags & kCrammedIDFlag) ? 2 : 3;
    // Guard against truncated malformed token streams.
    if (data.size() < offset + value_bytes) {
      DLOG(FATAL) << "Truncated token value field: size=" << data.size()
                  << " needed=" << (offset + value_bytes);
      value_id = -1;
      return false;
    }
    // Bounds are validated above; index via `data.data()` to avoid redundant
    // `absl::Span::operator[]` hardening checks.
    const uint8_t* ptr = data.data();
    uint32_t id = ((ptr[offset + 1] << 8) | ptr[offset]);
    if (flags & kCrammedIDFlag) {
      id |= ((ptr[0] & kUpperCrammedIDMask) << 16);
      offset += 2;
    } else {
      id |= (ptr[offset + 2] << 16);
      offset += 3;
    }
    value_id = id;
    return true;
  }
  // Guard against truncated malformed token streams.
  if (data.size() < offset) {
    DLOG(FATAL) << "Truncated token before value field: size=" << data.size()
                << " offset=" << offset;
    value_id = -1;
    return false;
  }
  value_id = -1;
  return true;
}

}  // namespace

#ifdef GOOGLE_JAPANESE_INPUT_BUILD

#else  // GOOGLE_JAPANESE_INPUT_BUILD

absl::string_view SystemDictionaryCodec::GetSectionNameForKey() const {
  return kKeySectionName;
}

absl::string_view SystemDictionaryCodec::GetSectionNameForValue() const {
  return kValueSectionName;
}

absl::string_view SystemDictionaryCodec::GetSectionNameForTokens() const {
  return kTokensSectionName;
}

absl::string_view SystemDictionaryCodec::GetSectionNameForPos() const {
  return kPosSectionName;
}

std::string SystemDictionaryCodec::EncodeKey(absl::string_view src) const {
  return EncodeDecodeKeyImpl(src);
}

std::string SystemDictionaryCodec::DecodeKey(absl::string_view src) const {
  return EncodeDecodeKeyImpl(src);
}

size_t SystemDictionaryCodec::GetEncodedKeyLength(absl::string_view src) const {
  return GetEncodedDecodedKeyLengthImpl(src);
}

size_t SystemDictionaryCodec::GetDecodedKeyLength(absl::string_view src) const {
  return GetEncodedDecodedKeyLengthImpl(src);
}

// This encodes each UCS4 character into following areas
// The trickier part in this encoding is handling of \0 byte in UCS4
// character. To avoid \0 in converted string, this function uses
// VALUE_CHAR_MARK_* markers.
//  Kanji in 0x4e00~0x97ff -> 0x01 0x00 ~ 0x4a 0xff (74*256 characters)
//  Hiragana 0x3041~0x3095 -> 0x4b~0x9f (84 characters)
//  Katakana 0x30a1~0x30fc -> 0x9f~0xfa (91 characters)
//  0x?? (ASCII) -> VALUE_CHAR_MARK_ASCII ??
//  0x??00 -> VALUE_CHAR_MARK_XX00 ??
//  Other 0x?? ?? -> VALUE_CHAR_MARK_OTHER ?? ??
//  0x?????? -> VALUE_CHAR_MARK_BIG ?? ?? ??

std::string SystemDictionaryCodec::EncodeValue(absl::string_view src) const {
  std::string dst;
  for (ConstChar32Iterator iter(src); !iter.Done(); iter.Next()) {
    static_assert(sizeof(uint32_t) == sizeof(char32_t),
                  "char32 must be 32-bit integer size.");
    const uint32_t c = iter.Get();
    if (c >= 0x3041 && c < 0x3095) {
      // Hiragana(85 characters) are encoded into 1 byte.
      dst.push_back(c - 0x3041 + kValueHiraganaOffset);
    } else if (c >= 0x30a1 && c < 0x30fd) {
      // Katakana (92 characters) are encoded into 1 byte.
      dst.push_back(c - 0x30a1 + kValueKatakanaOffset);
    } else if (c < 0x10000 && ((c >> 8) & 255) == 0) {
      // 0x00?? (ASCII) are encoded into 2 bytes.
      dst.push_back(kValueCharMarkAscii);
      dst.push_back(c & 255);
    } else if (c < 0x10000 && (c & 255) == 0) {
      // 0x??00 are encoded into 2 bytes.
      dst.push_back(kValueCharMarkXX00);
      dst.push_back((c >> 8) & 255);
    } else if (c >= 0x4e00 && c < 0x9800) {
      // Frequent Kanji and others (74*256 characters) are encoded
      // into 2 bytes.
      // (Kanji in 0x9800 to 0x9fff are encoded in 3 bytes)
      const int h = ((c - 0x4e00) >> 8) + kValueKanjiOffset;
      dst.push_back(h);
      dst.push_back(c & 255);
    } else if (0x10000 <= c && c <= 0x10ffff) {
      // characters encoded into 2-4bytes.
      int left = ((c >> 16) & 255);
      const int middle = ((c >> 8) & 255);
      const int right = (c & 255);
      if (middle == 0) {
        left |= kValueCharMarkCodepointMiddle0;
      }
      if (right == 0) {
        left |= kValueCharMarkCodepointRight0;
      }
      dst.push_back(kValueCharMarkCodepoint);
      dst.push_back(left);
      if (middle != 0) {
        dst.push_back(middle);
      }
      if (right != 0) {
        dst.push_back(right);
      }
    } else if (c <= 0x10ffff) {
      // Other characters encoded into 3 bytes.
      dst.push_back(kValueCharMarkOtherUcs2);
      dst.push_back((c >> 8) & 255);
      dst.push_back(c & 255);
    } else {
      // Guard against invalid Unicode codepoints (> U+10FFFF).
      DLOG(FATAL) << "Codepoint out of Unicode range: " << c;
    }
  }

  return dst;
}

std::string SystemDictionaryCodec::DecodeValue(absl::string_view src) const {
  std::string dst;
  const uint8_t* p = reinterpret_cast<const uint8_t*>(src.data());
  const uint8_t* const end = p + src.size();
  while (p < end) {
    int cc = p[0];
    int c = 0;
    if (kValueHiraganaOffset <= cc && cc < kValueKatakanaOffset) {
      // Hiragana
      c = 0x3041 + p[0] - kValueHiraganaOffset;
      p += 1;
    } else if (kValueKatakanaOffset <= cc && cc < kValueCharMarkAscii) {
      // Katakana
      c = 0x30a1 + p[0] - kValueKatakanaOffset;
      p += 1;
    } else if (cc == kValueCharMarkAscii) {
      if (!HasEncodedValueBytes(p, end, 2)) {
        break;
      }
      // Ascii
      c = p[1];
      p += 2;
    } else if (cc == kValueCharMarkXX00) {
      if (!HasEncodedValueBytes(p, end, 2)) {
        break;
      }
      // xx00
      c = (p[1] << 8);
      p += 2;
    } else if (cc == kValueCharMarkCodepoint) {
      // UCS4
      if (!DecodeCodepointValue(p, end, c)) {
        break;
      }
    } else if (cc == kValueCharMarkOtherUcs2) {
      if (!HasEncodedValueBytes(p, end, 3)) {
        break;
      }
      // other
      c = (p[1] << 8);
      c += p[2];
      p += 3;
    } else if (kValueKanjiOffset <= cc && cc < kValueHiraganaOffset) {
      if (!HasEncodedValueBytes(p, end, 2)) {
        break;
      }
      // Frequent kanji
      c = (((p[0] - kValueKanjiOffset) << 8) + 0x4e00);
      c += p[1];
      p += 2;
    } else {
      // Guard against malformed byte values in value_trie_.
      DLOG(FATAL) << "Invalid encoded value byte: " << cc;
      p += 1;
      continue;
    }
    Util::CodepointToUtf8Append(c, &dst);
  }
  return dst;
}

uint8_t SystemDictionaryCodec::GetTokensTerminationFlag() const {
  return kTokenTerminationFlag;
}

std::string SystemDictionaryCodec::EncodeTokens(
    absl::Span<const TokenInfo> tokens) const {
  std::string output;
  for (size_t i = 0; i < tokens.size(); ++i) {
    absl::StrAppend(&output, EncodeToken(tokens, i));
  }
  CHECK(output[0] != GetTokensTerminationFlag());
  return output;
}

// Each token is encoded as following.
//
// Flags: 1 byte
// Cost:
//  For words without homonyms, 1 byte
//  Other words, 2 bytes
// Pos:
//  For pos same as the previous token, 0 byte
//  For frequent pos, 1 byte
//  For pos of left id == right id, 2 bytes
//  For other pos-es left id + right id 3 bytes
// Index: (less than 2^22)
//  When kCrammedIDFlag is set, 2 bytes
//  Othewise, 3 bytes
std::string SystemDictionaryCodec::EncodeToken(
    absl::Span<const TokenInfo> tokens, int index) const {
  CHECK_LT(index, tokens.size());
  std::string output;

  // Determines the flags for this token.
  const uint8_t flags = GetFlagsForToken(tokens, index);

  // Encodes token into bytes.
  uint8_t buff[9];
  buff[0] = flags;
  int offset = 1;

  const TokenInfo& token_info = tokens[index];
  EncodePos(token_info, flags, buff, &offset);        // <= 3 bytes
  EncodeCost(token_info, buff, &offset);              // <= 2 bytes
  EncodeValueInfo(token_info, flags, buff, &offset);  // <= 3 bytes

  CHECK_LE(offset, 9);
  output.append(reinterpret_cast<char*>(buff), offset);
  return output;
}

bool SystemDictionaryCodec::DecodeToken(absl::Span<const uint8_t> data,
                                        TokenInfo& token_info,
                                        size_t& read_bytes) const {
  DCHECK(token_info.token);
  // Guard against truncated malformed token streams.
  if (data.size() < kMinEncodedTokenBytes) {
    DLOG(FATAL) << "Truncated encoded token: size=" << data.size();
    read_bytes = 0;
    return false;
  }

  const uint8_t flags = ReadFlags(data[0]);
  const size_t pos_bytes = GetPosEncodedBytes(flags);
  if (!HasValidEncodedTokenBounds(data, /*cost_offset=*/1 + pos_bytes,
                                  pos_bytes + GetValueEncodedBytes(flags))) {
    read_bytes = 0;
    return false;
  }

  if (flags & kSpellingCorrectionFlag) {
    token_info.token->attributes = Token::READING_CORRECTION;
  }

  size_t offset = 1;
  DecodePos(data, flags, token_info, offset);        // <= 3bytes
  DecodeCost(data, token_info, offset);              // <= 2bytes
  DecodeValueInfo(data, flags, token_info, offset);  // <= 3bytes
  DCHECK_LE(offset, kMaxEncodedTokenBytes);
  read_bytes = offset;
  return !(flags & kLastTokenFlag);
}

bool SystemDictionaryCodec::ReadTokenForReverseLookup(
    absl::Span<const uint8_t> data, int& value_id, size_t& read_bytes) const {
  // Guard against truncated malformed token streams.
  if (data.size() < kMinEncodedTokenBytes) {
    DLOG(FATAL) << "Truncated token for reverse lookup: size=" << data.size();
    value_id = -1;
    read_bytes = 0;
    return false;
  }

  const uint8_t flags = ReadFlags(data[0]);
  size_t offset = 1 + GetPosEncodedBytes(flags);
  // Guard against truncated malformed token streams.
  if (data.size() <= offset) {
    DLOG(FATAL) << "Truncated token before cost: size=" << data.size()
                << " offset=" << offset;
    value_id = -1;
    read_bytes = 0;
    return false;
  }
  offset += (data[offset] & kSmallCostFlag) ? 1 : 2;
  if (!ReadValueInfo(data, flags, value_id, offset)) {
    read_bytes = 0;
    return false;
  }
  read_bytes = offset;
  return !(flags & kLastTokenFlag);
}

#endif  // GOOGLE_JAPANESE_INPUT_BUILD

}  // namespace dictionary
}  // namespace mozc
