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

// System dictionary maintains following sections
//  (1) Key trie
//       Trie containing encoded key. Returns ids for lookup.
//       We can get the key using the id by performing reverse lookup
//       against the trie.
//  (2) Value trie
//       Trie containing encoded value. Returns ids for lookup.
//       We can get the value using the id by performing reverse lookup
//       against the trie.
//  (3) Token array
//       Array containing encoded tokens. Array index is the id in key trie.
//       Token contains cost, POS, the id in key trie, etc.
//  (4) Table for high frequent POS(left/right ID)
//       Frequenty appearing POSs are stored as POS ids in token info for
//       reducing binary size. This table is the map from the id to the
//       actual ids.

#include "dictionary/system/system_dictionary.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/memory/memory.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/bits.h"
#include "base/japanese_util.h"
#include "base/mmap.h"
#include "base/port.h"
#include "base/strings/unicode.h"
#include "base/util.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/file/codec.h"
#include "dictionary/file/dictionary_file.h"
#include "dictionary/system/codec.h"
#include "dictionary/system/key_expansion_table.h"
#include "dictionary/system/token_decode_iterator.h"
#include "dictionary/system/words_info.h"
#include "storage/louds/bit_vector_based_array.h"
#include "storage/louds/louds_trie.h"

namespace mozc {
namespace dictionary {

using ::mozc::storage::louds::BitVectorBasedArray;
using ::mozc::storage::louds::LoudsTrie;

namespace {

constexpr int kMinTokenArrayBlobSize = 4;

// TODO(noriyukit): The following parameters may not be well optimized.  In our
// experiments, Select1 is computational burden, so increasing cache size for
// lb1/select1 may improve performance.
constexpr size_t kKeyTrieLb0CacheSize = 1 * 1024;
constexpr size_t kKeyTrieLb1CacheSize = 1 * 1024;
constexpr size_t kKeyTrieSelect0CacheSize =
    port::IsApplicationBuild() ? 4 * 1024 : 16 * 1024;
constexpr size_t kKeyTrieSelect1CacheSize =
    port::IsApplicationBuild() ? 4 * 1024 : 16 * 1024;
constexpr size_t kKeyTrieTermvecCacheSize = 1 * 1024;

constexpr size_t kValueTrieLb0CacheSize = 1 * 1024;
constexpr size_t kValueTrieLb1CacheSize = 1 * 1024;
constexpr size_t kValueTrieSelect0CacheSize = 1 * 1024;
constexpr size_t kValueTrieSelect1CacheSize =
    port::IsApplicationBuild() ? 16 * 1024 : 64 * 1024;
constexpr size_t kValueTrieTermvecCacheSize = 4 * 1024;

// Expansion table format:
// "<Character to expand>[<Expanded character 1><Expanded character 2>...]"
//
// Only characters that will be encoded into 1-byte ASCII char are allowed in
// the table.
//
// Note that this implementation has potential issue that the key/values may
// be mixed.
// TODO(hidehiko): Clean up this hacky implementation.
constexpr absl::string_view kHiraganaExpansionTable[] = {
    "ああぁ",   "いいぃ",   "ううぅゔ", "ええぇ",   "おおぉ",   "かかが",
    "ききぎ",   "くくぐ",   "けけげ",   "ここご",   "ささざ",   "ししじ",
    "すすず",   "せせぜ",   "そそぞ",   "たただ",   "ちちぢ",   "つつっづ",
    "っっづ",   "ててで",   "ととど",   "ははばぱ", "ひひびぴ", "ふふぶぷ",
    "へへべぺ", "ほほぼぽ", "ややゃ",   "ゆゆゅ",   "よよょ",   "わわゎ",
};

void SetKeyExpansion(const char key, const absl::string_view expansion,
                     KeyExpansionTable* key_expansion_table) {
  key_expansion_table->Add(key, expansion);
}

void BuildHiraganaExpansionTable(const SystemDictionaryCodec& codec,
                                 KeyExpansionTable* encoded_table) {
  for (size_t index = 0; index < std::size(kHiraganaExpansionTable); ++index) {
    const std::string encoded = codec.EncodeKey(kHiraganaExpansionTable[index]);
    DCHECK(Util::IsAscii(encoded))
        << "Encoded expansion data are supposed to fit within ASCII";

    DCHECK_GT(encoded.size(), 0) << "Expansion data is empty";

    if (encoded.size() == 1) {
      continue;
    } else {
      SetKeyExpansion(encoded[0], encoded.substr(1), encoded_table);
    }
  }
}

inline absl::Span<const uint8_t> GetTokenArraySpan(
    const BitVectorBasedArray& token_array, int key_id) {
  // Guard against invalid negative key IDs from malformed trie lookups.
  if (key_id < 0) {
    DLOG(FATAL) << "Negative key_id in GetTokenArraySpan: " << key_id;
    return {};
  }
  return token_array.GetSpan(static_cast<size_t>(key_id));
}

// Iterator for scanning token array.
// This iterator does not return actual token info but returns
// id data and the position only.
// This will be used only for reverse lookup.
// Forward lookup does not need such iterator because it can access
// a token directly without linear scan.
//
//  Usage:
//    for (TokenScanIterator iter(codec_, token_array_);
//         !iter.Done(); iter.Next()) {
//      const TokenScanIterator::Result &result = iter.Get();
//      // Do something with |result|.
//    }
class TokenScanIterator {
 public:
  struct Result {
    // Value id for the current token
    int value_id;
    // Index (= key id) for the current token
    int index;
    // Byte offset from the tokens section beginning.
    uint32_t tokens_offset;
  };

  TokenScanIterator(const TokenScanIterator&) = delete;
  TokenScanIterator& operator=(const TokenScanIterator&) = delete;
  TokenScanIterator(const SystemDictionaryCodec& codec,
                    const BitVectorBasedArray& token_array)
      : codec_(codec),
        tokens_data_(token_array.data()),
        termination_flag_(codec.GetTokensTerminationFlag()),
        state_(HAS_NEXT),
        offset_(0),
        tokens_offset_(0),
        index_(0) {
    NextInternal();
  }

  ~TokenScanIterator() = default;

  const Result& Get() const { return result_; }

  bool Done() const { return state_ == DONE; }

  void Next() {
    DCHECK_NE(state_, DONE);
    // Fail-closed guard for release builds if a caller advances past DONE.
    if (state_ == DONE) {
      return;
    }
    NextInternal();
  }

 private:
  enum State {
    HAS_NEXT,
    DONE,
  };

  void NextInternal() {
    // Guard against malformed token streams missing the termination flag.
    if (offset_ >= tokens_data_.size()) {
      DLOG(FATAL) << "TokenScanIterator reached end without termination flag: "
                  << "offset=" << offset_ << " size=" << tokens_data_.size();
      state_ = DONE;
      return;
    }
    const uint8_t* ptr = tokens_data_.data();
    // Normal end-of-table sentinel (0xff).
    if (ptr[offset_] == termination_flag_) {
      state_ = DONE;
      return;
    }
    size_t read_bytes = 0;
    result_.value_id = -1;
    result_.index = index_;
    result_.tokens_offset = tokens_offset_;
    const bool has_more = codec_.ReadTokenForReverseLookup(
        absl::MakeConstSpan(ptr + offset_, tokens_data_.size() - offset_),
        result_.value_id, read_bytes);
    // Stop if ReadTokenForReverseLookup failed on malformed data (already
    // logged by ReadTokenForReverseLookup).
    if (read_bytes == 0) {
      state_ = DONE;
      return;
    }
    DCHECK_LE(read_bytes, tokens_data_.size() - offset_);
    if (!has_more) {
      size_t tokens_size = offset_ + read_bytes - tokens_offset_;
      if (tokens_size < kMinTokenArrayBlobSize) {
        tokens_size = kMinTokenArrayBlobSize;
      }
      // Guard against malformed token streams where padding to
      // kMinTokenArrayBlobSize would exceed the remaining token payload or
      // overflow Result fields. In release builds, clamp offset_ to the end so
      // the token already decoded into result_ is still yielded on this
      // iteration and the next Next() terminates cleanly at offset_ >= size().
      if (tokens_size > tokens_data_.size() - tokens_offset_ ||
          tokens_size > std::numeric_limits<uint32_t>::max() - tokens_offset_ ||
          index_ == std::numeric_limits<int>::max()) {
        DLOG(FATAL) << "Token blob padding exceeds bounds or overflows fields: "
                    << "tokens_offset=" << tokens_offset_
                    << " tokens_size=" << tokens_size
                    << " size=" << tokens_data_.size() << " index=" << index_;
        offset_ = tokens_data_.size();
      } else {
        tokens_offset_ += static_cast<uint32_t>(tokens_size);
        ++index_;
        offset_ = tokens_offset_;
      }
    } else {
      offset_ += read_bytes;
    }
  }

  const SystemDictionaryCodec& codec_;
  absl::Span<const uint8_t> tokens_data_;
  const uint8_t termination_flag_;
  State state_;
  Result result_;
  size_t offset_;
  uint32_t tokens_offset_;
  int index_;
};

struct ReverseLookupResult {
  ReverseLookupResult() : tokens_offset(0), id_in_key_trie(-1) {}
  // Byte offset from the tokens section beginning.
  uint32_t tokens_offset;
  // Id in key trie (-1 indicates an uninitialized slot).
  int id_in_key_trie;
};

// Returns true if `value_id` is a valid index into `value_trie_`
// (`0 <= value_id < max_num_values`). `-1` is a normal sentinel for tokens
// without a value_trie_ entry (hiragana/katakana/same-as-prev). Any other
// out-of-range ID indicates malformed dictionary data and triggers DLOG(FATAL)
// when `log_on_error` is true.
inline bool IsValidReverseLookupValueId(int value_id, uint32_t max_num_values,
                                        bool log_on_error) {
  if (static_cast<uint32_t>(value_id) < max_num_values) {
    return true;
  }
  if (log_on_error && value_id != -1) {
    DLOG(FATAL) << "Out-of-bounds reverse lookup value_id: " << value_id
                << " max_num_values=" << max_num_values;
  }
  return false;
}

}  // namespace

class SystemDictionary::ReverseLookupCache {
 public:
  ReverseLookupCache() = default;
  ReverseLookupCache(const ReverseLookupCache&) = delete;
  ReverseLookupCache& operator=(const ReverseLookupCache&) = delete;

  bool IsAvailable(const absl::btree_set<uint32_t>& id_set) const {
    // absl::c_all_of returns true if id_set is empty regardless of the
    // condition.
    return absl::c_all_of(
        id_set, [&](const uint32_t id) { return results_.contains(id); });
  }

  absl::btree_multimap<uint32_t, ReverseLookupResult> results_;
};

class SystemDictionary::ReverseLookupIndex {
 public:
  ReverseLookupIndex(const ReverseLookupIndex&) = delete;
  ReverseLookupIndex& operator=(const ReverseLookupIndex&) = delete;
  ReverseLookupIndex(const SystemDictionaryCodec& codec,
                     const BitVectorBasedArray& token_array,
                     int max_num_values) {
    // Guard against an empty or malformed value_trie_.
    if (max_num_values <= 0) {
      if (max_num_values < 0) {
        DLOG(FATAL) << "Negative value_trie num_keys: " << max_num_values;
      }
      index_size_ = 0;
      return;
    }
    const uint32_t max_values = static_cast<uint32_t>(max_num_values);
    // Gets id size, ignoring out-of-range value IDs from malformed tokens so
    // allocation stays bounded by value_trie.num_keys().
    int value_id_max = -1;
    for (TokenScanIterator iter(codec, token_array); !iter.Done();
         iter.Next()) {
      const TokenScanIterator::Result& result = iter.Get();
      if (IsValidReverseLookupValueId(result.value_id, max_values,
                                      /*log_on_error=*/true)) {
        value_id_max = std::max(value_id_max, result.value_id);
      }
    }

    if (value_id_max < 0) {
      index_size_ = 0;
      return;
    }
    index_size_ = static_cast<size_t>(value_id_max) + 1;
    index_ = std::make_unique<ReverseLookupResultArray[]>(index_size_);

    // Gets result size for each ids.
    for (TokenScanIterator iter(codec, token_array); !iter.Done();
         iter.Next()) {
      const TokenScanIterator::Result& result = iter.Get();
      if (IsValidReverseLookupValueId(result.value_id, max_values,
                                      /*log_on_error=*/false)) {
        DCHECK_LT(static_cast<size_t>(result.value_id), index_size_);
        ++(index_[result.value_id].size);
      }
    }

    for (size_t i = 0; i < index_size_; ++i) {
      index_[i].results =
          std::make_unique<ReverseLookupResult[]>(index_[i].size);
    }

    // Builds index.
    for (TokenScanIterator iter(codec, token_array); !iter.Done();
         iter.Next()) {
      const TokenScanIterator::Result& result = iter.Get();
      if (!IsValidReverseLookupValueId(result.value_id, max_values,
                                       /*log_on_error=*/false)) {
        continue;
      }

      DCHECK_LT(static_cast<size_t>(result.value_id), index_size_);
      ReverseLookupResultArray* result_array = &index_[result.value_id];

      // Finds uninitialized result.
      for (size_t result_index = 0; result_index < result_array->size;
           ++result_index) {
        if (result_array->results[result_index].id_in_key_trie == -1) {
          result_array->results[result_index].tokens_offset =
              result.tokens_offset;
          result_array->results[result_index].id_in_key_trie = result.index;
          break;
        }
      }
    }

    CHECK(index_ != nullptr);
  }

  ~ReverseLookupIndex() = default;

  void FillResultMap(
      const absl::btree_set<uint32_t>& id_set,
      absl::btree_multimap<uint32_t, ReverseLookupResult>& result_map) const {
    for (const uint32_t id : id_set) {
      // Normal when trailing value_trie_ IDs are not referenced by any indexed
      // token (or were skipped as malformed in release builds).
      if (id >= index_size_) {
        continue;
      }
      const ReverseLookupResultArray& result_array = index_[id];
      for (size_t i = 0; i < result_array.size; ++i) {
        result_map.emplace(id, result_array.results[i]);
      }
    }
  }

 private:
  struct ReverseLookupResultArray {
    ReverseLookupResultArray() : size(0) {}
    // Use std::unique_ptr for reducing memory consumption as possible.
    // Using vector requires 90 MB even when we call resize explicitly.
    // On the other hand, std::unique_ptr requires 57 MB.
    std::unique_ptr<ReverseLookupResult[]> results;
    size_t size;
  };

  // Use scoped array for reducing memory consumption as possible.
  std::unique_ptr<ReverseLookupResultArray[]> index_;
  size_t index_size_;
};

struct SystemDictionary::PredictiveLookupSearchState {
  PredictiveLookupSearchState() : key_pos(0), num_expanded(0) {}
  PredictiveLookupSearchState(const storage::louds::LoudsTrie::Node& n,
                              size_t pos, int expanded)
      : node(n), key_pos(pos), num_expanded(expanded) {}

  storage::louds::LoudsTrie::Node node;
  size_t key_pos;
  int num_expanded;
};

SystemDictionary::Builder::Builder(absl::string_view filename)
    : spec_(std::make_unique<Specification>(Specification::FILENAME, filename,
                                            "", NONE)) {}

SystemDictionary::Builder::Builder(const char* ptr, int len)
    : spec_(std::make_unique<Specification>(
          Specification::IMAGE, "", absl::string_view(ptr, len), NONE)) {}

SystemDictionary::Builder& SystemDictionary::Builder::SetOptions(
    Options options) {
  spec_->options = options;
  return *this;
}

absl::StatusOr<std::unique_ptr<SystemDictionary>>
SystemDictionary::Builder::Build() {
  // Use WrapUnique because SystemDictionary() is private.
  auto instance = absl::WrapUnique(new SystemDictionary());

  switch (spec_->type) {
    case Specification::FILENAME: {
      auto status = instance->dictionary_file_->OpenFromFile(spec_->filename);
      if (!status.ok()) {
        return status;
      }
      break;
    }
    case Specification::IMAGE: {
      // Make the dictionary not to be paged out.
      // We don't check the return value because the process doesn't necessarily
      // has the privilege to mlock.
      // Note that we don't munlock the space because it's always better to keep
      // the singleton system dictionary paged in as long as the process runs.
      Mmap::MaybeMLock(spec_->image.data(), spec_->image.size());
      auto status = instance->dictionary_file_->OpenFromImage(spec_->image);
      if (!status.ok()) {
        return status;
      }
      break;
    }
    default:
      return absl::InvalidArgumentError("Invalid spec type");
  }

  if (!instance->OpenDictionaryFile(
          (spec_->options & ENABLE_REVERSE_LOOKUP_INDEX) != 0)) {
    return absl::UnknownError("Failed to create system dictionary");
  }

  return instance;
}

SystemDictionary::SystemDictionary()
    : dictionary_file_(std::make_unique<DictionaryFile>(file_codec_)) {}

SystemDictionary::~SystemDictionary() = default;

bool SystemDictionary::OpenDictionaryFile(bool enable_reverse_lookup_index) {
  std::optional<absl::string_view> key_image =
      dictionary_file_->GetSection(codec_.GetSectionNameForKey());
  std::optional<absl::string_view> value_image =
      dictionary_file_->GetSection(codec_.GetSectionNameForValue());
  std::optional<absl::string_view> token_image =
      dictionary_file_->GetSection(codec_.GetSectionNameForTokens());
  std::optional<absl::string_view> frequent_pos_image =
      dictionary_file_->GetSection(codec_.GetSectionNameForPos());

  if (!key_image.has_value() || !value_image.has_value() ||
      !token_image.has_value() || !frequent_pos_image.has_value()) {
    return false;
  }

  if (!key_trie_.Open(*key_image, kKeyTrieLb0CacheSize, kKeyTrieLb1CacheSize,
                      kKeyTrieSelect0CacheSize, kKeyTrieSelect1CacheSize,
                      kKeyTrieTermvecCacheSize)) {
    LOG(ERROR) << "cannot open key trie";
    return false;
  }

  BuildHiraganaExpansionTable(codec_, &hiragana_expansion_table_);

  if (!value_trie_.Open(*value_image, kValueTrieLb0CacheSize,
                        kValueTrieLb1CacheSize, kValueTrieSelect0CacheSize,
                        kValueTrieSelect1CacheSize,
                        kValueTrieTermvecCacheSize)) {
    LOG(ERROR) << "can not open value trie";
    return false;
  }

  if (!token_array_.Open(*token_image)) {
    LOG(ERROR) << "cannot open token array";
    return false;
  }
  frequent_pos_ = MakeAlignedConstSpan<uint32_t>(frequent_pos_image.value());

  if (enable_reverse_lookup_index) {
    InitReverseLookupIndex();
  }

  return true;
}

void SystemDictionary::InitReverseLookupIndex() {
  if (reverse_lookup_index_ != nullptr) {
    return;
  }
  reverse_lookup_index_ = std::make_unique<ReverseLookupIndex>(
      codec_, token_array_, value_trie_.num_keys());
}

bool SystemDictionary::HasKey(absl::string_view key) const {
  return key_trie_.HasKey(codec_.EncodeKey(key));
}

bool SystemDictionary::HasValue(absl::string_view value) const {
  if (value_trie_.HasKey(codec_.EncodeValue(value))) {
    return true;
  }

  // Because Hiragana, Katakana and Alphabet words are not stored in the
  // value_trie for the data compression.  They are only stored in the
  // key_trie with flags.  So we also need to check the existence in
  // the key_trie.

  // Normalize the value as the key.  This process depends on the
  // implementation of SystemDictionaryBuilder::BuildValueTrie.
  const std::string key = japanese_util::KatakanaToHiragana(value);

  const int key_id = key_trie_.ExactSearch(codec_.EncodeKey(key));
  if (key_id == -1) {
    return false;
  }

  // We need to check the contents of value_trie for Katakana values.
  // If (key, value) = (かな, カナ) is in the dictionary, "カナ" is
  // not used as a key for value_trie or key_trie.  Only "かな" is
  // used as a key for key_trie.  If we accept this limitation, we can
  // skip the following code.
  //
  // If we add "if (key == value) return true;" here, we can check
  // almost all cases of Hiragana and Alphabet words without the
  // following iteration.  However, when (mozc, MOZC) is stored but
  // (mozc, mozc) is NOT stored, HasValue("mozc") wrongly returns
  // true.

  // Get the block of tokens for this key.
  const absl::Span<const uint8_t> encoded_tokens =
      GetTokenArraySpan(token_array_, key_id);

  // Check tokens.
  for (TokenDecodeIterator iter(codec_, value_trie_, frequent_pos_, key,
                                encoded_tokens);
       !iter.Done(); iter.Next()) {
    const Token* token = iter.Get().token;
    if (value == token->value) {
      return true;
    }
  }
  return false;
}

void SystemDictionary::CollectPredictiveNodesInBfsOrder(
    absl::string_view encoded_key, const KeyExpansionTable& table, size_t limit,
    std::vector<PredictiveLookupSearchState>* result) const {
  std::queue<PredictiveLookupSearchState> queue;
  queue.push(PredictiveLookupSearchState(LoudsTrie::Node(), 0, false));
  do {
    PredictiveLookupSearchState state = queue.front();
    queue.pop();

    // Update traversal state for |encoded_key| and its expanded keys.
    if (state.key_pos < encoded_key.size()) {
      const char target_char = encoded_key[state.key_pos];
      const ExpandedKey& chars = table.ExpandKey(target_char);

      for (key_trie_.MoveToFirstChild(&state.node);
           key_trie_.IsValidNode(state.node);
           key_trie_.MoveToNextSibling(&state.node)) {
        const char c = key_trie_.GetEdgeLabelToParentNode(state.node);
        if (!chars.IsHit(c)) {
          continue;
        }
        const int num_expanded =
            state.num_expanded + static_cast<int>(c != target_char);
        queue.push(PredictiveLookupSearchState(state.node, state.key_pos + 1,
                                               num_expanded));
      }
      continue;
    }

    // Collect prediction keys (state.key_pos >= encoded_key.size()).
    if (key_trie_.IsTerminalNode(state.node)) {
      result->push_back(state);
    }

    // Collected enough entries.  Collect all the remaining keys that have the
    // same length as the longest key.
    if (result->size() > limit) {
      // The current key is the longest because of BFS property.
      const size_t max_key_len = state.key_pos;
      while (!queue.empty()) {
        state = queue.front();
        queue.pop();
        if (state.key_pos > max_key_len) {
          // Key length in the queue is monotonically increasing because of BFS
          // property.  So we don't need to check all the elements in the queue.
          break;
        }
        DCHECK_EQ(state.key_pos, max_key_len);
        if (key_trie_.IsTerminalNode(state.node)) {
          result->push_back(state);
        }
      }
      break;
    }

    // Update traversal state for children.
    for (key_trie_.MoveToFirstChild(&state.node);
         key_trie_.IsValidNode(state.node);
         key_trie_.MoveToNextSibling(&state.node)) {
      queue.push(PredictiveLookupSearchState(state.node, state.key_pos + 1,
                                             state.num_expanded));
    }
  } while (!queue.empty());
}

void SystemDictionary::LookupPredictive(absl::string_view key,
                                        Callback* callback) const {
  // Do nothing for empty key, although looking up all the entries with empty
  // string seems natural.
  if (key.empty()) {
    return;
  }

  const std::string encoded_key = codec_.EncodeKey(key);
  if (encoded_key.size() > LoudsTrie::kMaxDepth) {
    return;
  }

  const KeyExpansionTable& table =
      callback->IsKanaModifierInsensitiveConversion()
          ? hiragana_expansion_table_
          : KeyExpansionTable::GetDefaultInstance();

  // TODO(noriyukit): Lookup limit should be implemented at caller side by using
  // callback mechanism.  This hard-coding limits the capability and generality
  // of dictionary module.  CollectPredictiveNodesInBfsOrder() and the following
  // loop for callback should be integrated for this purpose.
  constexpr size_t kLookupLimit = 64;
  std::vector<PredictiveLookupSearchState> result;
  result.reserve(kLookupLimit);
  CollectPredictiveNodesInBfsOrder(encoded_key, table, kLookupLimit, &result);

  // Reused buffer and instances inside the following loop.
  char encoded_actual_key_buffer[LoudsTrie::kMaxDepth + 1];
  std::string decoded_key, actual_key_str;
  decoded_key.reserve(key.size() * 2);
  actual_key_str.reserve(key.size() * 2);
  for (size_t i = 0; i < result.size(); ++i) {
    const PredictiveLookupSearchState& state = result[i];

    // Computes the actual key.  For example:
    // key = "くー"
    // encoded_actual_key = encode("ぐーぐる")  [expanded]
    // encoded_actual_key_prediction_suffix = encode("ぐる")
    const absl::string_view encoded_actual_key =
        key_trie_.RestoreKeyString(state.node, encoded_actual_key_buffer);
    const absl::string_view encoded_actual_key_prediction_suffix =
        absl::ClippedSubstr(encoded_actual_key, encoded_key.size(),
                            encoded_actual_key.size() - encoded_key.size());

    // decoded_key = "くーぐる" (= key + prediction suffix)
    decoded_key.clear();
    decoded_key.assign(key.data(), key.size());
    absl::StrAppend(&decoded_key,
                    codec_.DecodeKey(encoded_actual_key_prediction_suffix));
    switch (callback->OnKey(decoded_key)) {
      case Callback::TRAVERSE_DONE:
        return;
      case Callback::TRAVERSE_NEXT_KEY:
        continue;
      case DictionaryInterface::Callback::TRAVERSE_CULL:
        LOG(FATAL) << "Culling is not implemented.";
      default:
        break;
    }

    absl::string_view actual_key;
    if (state.num_expanded > 0) {
      actual_key_str = codec_.DecodeKey(encoded_actual_key);
      actual_key = actual_key_str;
    } else {
      actual_key = decoded_key;
    }
    switch (
        callback->OnActualKey(decoded_key, actual_key, state.num_expanded)) {
      case Callback::TRAVERSE_DONE:
        return;
      case Callback::TRAVERSE_NEXT_KEY:
        continue;
      case Callback::TRAVERSE_CULL:
        LOG(FATAL) << "Culling is not implemented.";
      default:
        break;
    }

    const int key_id = key_trie_.GetKeyIdOfTerminalNode(state.node);
    for (TokenDecodeIterator iter(codec_, value_trie_, frequent_pos_,
                                  actual_key,
                                  GetTokenArraySpan(token_array_, key_id));
         !iter.Done(); iter.Next()) {
      const TokenInfo& token_info = iter.Get();
      // Note: Do not std::move(*token_info.token). TokenDecodeIterator reuses
      // its internal Token instance (especially token_.value) across iterations
      // when decoding tokens with SAME_AS_PREV_VALUE. Passing by lvalue creates
      // a copy in OnToken's parameter while keeping iter's internal state
      // intact.
      const Callback::ResultType result =
          callback->OnToken(decoded_key, actual_key, *token_info.token);
      if (result == Callback::TRAVERSE_DONE) {
        return;
      }
      if (result == Callback::TRAVERSE_NEXT_KEY) {
        break;
      }
      DCHECK_NE(Callback::TRAVERSE_CULL, result) << "Not implemented";
    }
  }
}

namespace {

// An implementation of prefix search without key expansion.  Runs |callback|
// for prefixes of |encoded_key| in |key_trie|.
// Args:
//   key_trie, value_trie, token_array, codec, frequent_pos:
//     Members in SystemDictionary.
//   key:
//     The head address of the original key before applying codec.
//   encoded_key:
//     The encoded |key|.
//   callback:
//     A callback function to be called.
//   token_filter:
//     A functor of signature bool(const TokenInfo &).  Only tokens for which
//     this functor returns true are passed to callback function.
template <typename Func>
void RunCallbackOnEachPrefix(
    const LoudsTrie& key_trie, const LoudsTrie& value_trie,
    const BitVectorBasedArray& token_array, const SystemDictionaryCodec& codec,
    absl::Span<const uint32_t> frequent_pos, absl::string_view key,
    absl::string_view encoded_key, DictionaryInterface::Callback* callback,
    Func token_filter) {
  typedef DictionaryInterface::Callback Callback;
  LoudsTrie::Node node;
  for (absl::string_view::size_type i = 0; i < encoded_key.size();) {
    if (!key_trie.MoveToChildByLabel(encoded_key[i], &node)) {
      return;
    }
    ++i;  // Increment here for next loop and |encoded_prefix| defined below.
    if (!key_trie.IsTerminalNode(node)) {
      continue;
    }
    const absl::string_view encoded_prefix = encoded_key.substr(0, i);
    const absl::string_view prefix =
        key.substr(0, codec.GetDecodedKeyLength(encoded_prefix));

    switch (callback->OnKey(prefix)) {
      case Callback::TRAVERSE_DONE:
      case Callback::TRAVERSE_CULL:
        return;
      case Callback::TRAVERSE_NEXT_KEY:
        continue;
      default:
        break;
    }

    switch (callback->OnActualKey(prefix, prefix, false)) {
      case Callback::TRAVERSE_DONE:
      case Callback::TRAVERSE_CULL:
        return;
      case Callback::TRAVERSE_NEXT_KEY:
        continue;
      default:
        break;
    }

    const int key_id = key_trie.GetKeyIdOfTerminalNode(node);
    for (TokenDecodeIterator iter(codec, value_trie, frequent_pos, prefix,
                                  GetTokenArraySpan(token_array, key_id));
         !iter.Done(); iter.Next()) {
      const TokenInfo& token_info = iter.Get();
      if (!token_filter(token_info)) {
        continue;
      }
      // Note: Do not std::move(*token_info.token). TokenDecodeIterator reuses
      // token_ across iterations for SAME_AS_PREV_VALUE.
      const Callback::ResultType res =
          callback->OnToken(prefix, prefix, *token_info.token);
      if (res == Callback::TRAVERSE_DONE || res == Callback::TRAVERSE_CULL) {
        return;
      }
      if (res == Callback::TRAVERSE_NEXT_KEY) {
        break;
      }
    }
  }
}

class ReverseLookupCallbackWrapper : public DictionaryInterface::Callback {
 public:
  explicit ReverseLookupCallbackWrapper(DictionaryInterface::Callback* callback)
      : callback_(callback) {}
  ~ReverseLookupCallbackWrapper() override = default;
  SystemDictionary::Callback::ResultType OnToken(absl::string_view key,
                                                 absl::string_view actual_key,
                                                 Token token) override {
    token.key.swap(token.value);
    return callback_->OnToken(key, actual_key, std::move(token));
  }

  DictionaryInterface::Callback* callback_;
};

}  // namespace

// Recursive implementation of depth-first prefix search with key expansion.
// Input parameters:
//   key:
//     The head address of the original key before applying codec.
//   encoded_key:
//     The encoded |key|.
//   table:
//     Key expansion table.
//   callback:
//     A callback function to be called.
// Parameters for recursion:
//   node:
//     Stores the current location in |key_trie_|.
//   key_pos:
//     Depth of node, i.e., encoded_key.substr(0, key_pos) is the current prefix
//     for search.
//   num_expanded:
//     the number of chharacters expanded. if non zero, characters are expanded.
//   actual_key_buffer:
//     Buffer for storing actually used characters to reach this node, i.e.,
//     absl::string_view(actual_key_buffer, key_pos) is the matched prefix using
//     key expansion.
//   actual_prefix:
//     A reused string for decoded actual key.  This is just for performance
//     purpose.
DictionaryInterface::Callback::ResultType
SystemDictionary::LookupPrefixWithKeyExpansionImpl(
    absl::string_view key, absl::string_view encoded_key,
    const KeyExpansionTable& table, Callback* callback, LoudsTrie::Node node,
    absl::string_view::size_type key_pos, int num_expanded,
    char* actual_key_buffer, std::string* actual_prefix) const {
  // This do-block handles a terminal node and callback.  do-block is used to
  // break the block and continue to the subsequent traversal phase.
  do {
    if (!key_trie_.IsTerminalNode(node)) {
      break;
    }

    const absl::string_view encoded_prefix = encoded_key.substr(0, key_pos);
    const absl::string_view prefix =
        key.substr(0, codec_.GetDecodedKeyLength(encoded_prefix));
    Callback::ResultType result = callback->OnKey(prefix);
    if (result == Callback::TRAVERSE_DONE ||
        result == Callback::TRAVERSE_CULL) {
      return result;
    }
    if (result == Callback::TRAVERSE_NEXT_KEY) {
      break;  // Go to the traversal phase.
    }

    const absl::string_view encoded_actual_prefix(actual_key_buffer, key_pos);
    *actual_prefix = codec_.DecodeKey(encoded_actual_prefix);
    result = callback->OnActualKey(prefix, *actual_prefix, num_expanded);
    if (result == Callback::TRAVERSE_DONE ||
        result == Callback::TRAVERSE_CULL) {
      return result;
    }
    if (result == Callback::TRAVERSE_NEXT_KEY) {
      break;  // Go to the traversal phase.
    }

    const int key_id = key_trie_.GetKeyIdOfTerminalNode(node);
    for (TokenDecodeIterator iter(codec_, value_trie_, frequent_pos_,
                                  *actual_prefix,
                                  GetTokenArraySpan(token_array_, key_id));
         !iter.Done(); iter.Next()) {
      const TokenInfo& token_info = iter.Get();
      // Note: Do not std::move(*token_info.token). TokenDecodeIterator reuses
      // token_ across iterations for SAME_AS_PREV_VALUE.
      result = callback->OnToken(prefix, *actual_prefix, *token_info.token);
      if (result == Callback::TRAVERSE_DONE ||
          result == Callback::TRAVERSE_CULL) {
        return result;
      }
      if (result == Callback::TRAVERSE_NEXT_KEY) {
        break;  // Go to the traversal phase.
      }
    }
  } while (false);

  // Traversal phase.
  if (key_pos == encoded_key.size()) {
    return Callback::TRAVERSE_CONTINUE;
  }
  // Normal bound for overlong user queries exceeding LoudsTrie::kMaxDepth
  // (actual_key_buffer has size LoudsTrie::kMaxDepth + 1).
  if (key_pos >= LoudsTrie::kMaxDepth) {
    return Callback::TRAVERSE_CONTINUE;
  }
  const char current_char = encoded_key[key_pos];
  const ExpandedKey& chars = table.ExpandKey(current_char);
  for (key_trie_.MoveToFirstChild(&node); key_trie_.IsValidNode(node);
       key_trie_.MoveToNextSibling(&node)) {
    const char c = key_trie_.GetEdgeLabelToParentNode(node);
    if (!chars.IsHit(c)) {
      continue;
    }
    actual_key_buffer[key_pos] = c;
    const Callback::ResultType result = LookupPrefixWithKeyExpansionImpl(
        key, encoded_key, table, callback, node, key_pos + 1,
        num_expanded + static_cast<int>(c != current_char), actual_key_buffer,
        actual_prefix);
    if (result == Callback::TRAVERSE_DONE) {
      return Callback::TRAVERSE_DONE;
    }
  }

  return Callback::TRAVERSE_CONTINUE;
}

void SystemDictionary::LookupPrefix(absl::string_view key,
                                    Callback* callback) const {
  const std::string encoded_key = codec_.EncodeKey(key);

  if (!callback->IsKanaModifierInsensitiveConversion()) {
    RunCallbackOnEachPrefix(key_trie_, value_trie_, token_array_, codec_,
                            frequent_pos_, key, encoded_key, callback,
                            // Select all tokens.
                            [](const TokenInfo& token_info) { return true; });
    return;
  }

  char actual_key_buffer[LoudsTrie::kMaxDepth + 1];
  std::string actual_prefix;
  actual_prefix.reserve(key.size() * 3);
  LookupPrefixWithKeyExpansionImpl(key, encoded_key, hiragana_expansion_table_,
                                   callback, LoudsTrie::Node(), 0, false,
                                   actual_key_buffer, &actual_prefix);
}

void SystemDictionary::LookupExact(absl::string_view key,
                                   Callback* callback) const {
  // Find the key in the key trie.
  const int key_id = key_trie_.ExactSearch(codec_.EncodeKey(key));
  if (key_id == -1) {
    return;
  }
  if (callback->OnKey(key) != Callback::TRAVERSE_CONTINUE) {
    return;
  }
  if (callback->OnActualKey(key, key, /* num_expanded= */ 0) !=
      Callback::TRAVERSE_CONTINUE) {
    return;
  }
  // Callback on each token.
  for (TokenDecodeIterator iter(codec_, value_trie_, frequent_pos_, key,
                                GetTokenArraySpan(token_array_, key_id));
       !iter.Done(); iter.Next()) {
    // Note: Do not std::move(*iter.Get().token). TokenDecodeIterator reuses
    // token_ across iterations for SAME_AS_PREV_VALUE.
    if (callback->OnToken(key, key, *iter.Get().token) !=
        Callback::TRAVERSE_CONTINUE) {
      break;
    }
  }
}

void SystemDictionary::LookupReverse(absl::string_view str,
                                     Callback* callback) const {
  // 1st step: Hiragana/Katakana are not in the value trie
  // 2nd step: Reverse lookup in value trie
  ReverseLookupCallbackWrapper callback_wrapper(callback);
  RegisterReverseLookupTokensForT13N(str, &callback_wrapper);
  RegisterReverseLookupTokensForValue(str, &callback_wrapper);
}

namespace {

inline void AddKeyIdsOfAllPrefixes(const LoudsTrie& trie, absl::string_view key,
                                   absl::btree_set<uint32_t>& key_ids) {
  trie.PrefixSearch(key, [&](absl::string_view key, size_t prefix_len,
                             const LoudsTrie& trie, LoudsTrie::Node node) {
    const int id = trie.GetKeyIdOfTerminalNode(node);
    // Guard against malformed trie terminal nodes returning negative IDs.
    if (id < 0) {
      DLOG(FATAL) << "Negative key ID from terminal node: " << id;
      return;
    }
    key_ids.insert(static_cast<uint32_t>(id));
  });
}

}  // namespace

void SystemDictionary::PopulateReverseLookupCache(absl::string_view str) const {
  if (reverse_lookup_index_ != nullptr) {
    // We don't need to prepare cache for the current reverse conversion,
    // as we have already built the index for reverse lookup.
    return;
  }

  auto reverse_lookup_cache = std::make_shared<ReverseLookupCache>();

  // Iterate each suffix and collect IDs of all substrings.
  absl::btree_set<uint32_t> id_set;
  int pos = 0;
  std::string lookup_key;
  lookup_key.reserve(str.size());
  while (pos < str.size()) {
    const absl::string_view suffix = absl::ClippedSubstr(str, pos);
    lookup_key = codec_.EncodeValue(suffix);
    AddKeyIdsOfAllPrefixes(value_trie_, lookup_key, id_set);
    pos += strings::OneCharLen(suffix.data());
  }
  // Collect tokens for all IDs.
  ScanTokens(id_set, *reverse_lookup_cache);

  reverse_lookup_cache_.store(std::move(reverse_lookup_cache));
}

void SystemDictionary::ClearReverseLookupCache() const {
  reverse_lookup_cache_.store(nullptr);
}

void SystemDictionary::RegisterReverseLookupTokensForT13N(
    absl::string_view value, Callback* callback) const {
  const std::string hiragana_value = japanese_util::KatakanaToHiragana(value);
  const std::string encoded_key = codec_.EncodeKey(hiragana_value);
  std::string prev_value;
  prev_value.reserve(LoudsTrie::kMaxDepth * 3);
  RunCallbackOnEachPrefix(
      key_trie_, value_trie_, token_array_, codec_, frequent_pos_,
      hiragana_value, encoded_key, callback, [&](const TokenInfo& token_info) {
        // Skip spelling corrections.
        if (token_info.token->attributes & Token::READING_CORRECTION) {
          return false;
        }
        if (token_info.value_type != TokenInfo::AS_IS_HIRAGANA &&
            token_info.value_type != TokenInfo::AS_IS_KATAKANA) {
          // SAME_AS_PREV_VALUE may be t13n token.
          prev_value =
              japanese_util::KatakanaToHiragana(token_info.token->value);
          if (token_info.token->key != prev_value) {
            return false;
          }
        }
        return true;
      });
}

void SystemDictionary::RegisterReverseLookupTokensForValue(
    absl::string_view value, Callback* callback) const {
  const std::string lookup_key = codec_.EncodeValue(value);

  absl::btree_set<uint32_t> id_set;
  AddKeyIdsOfAllPrefixes(value_trie_, lookup_key, id_set);

  const ReverseLookupCache* results = nullptr;
  ReverseLookupCache non_cached_results;
  std::shared_ptr<ReverseLookupCache> cached_results;
  if (reverse_lookup_index_ != nullptr) {
    reverse_lookup_index_->FillResultMap(id_set, non_cached_results.results_);
    results = &non_cached_results;
  } else if (cached_results = reverse_lookup_cache_.load();
             (cached_results && cached_results->IsAvailable(id_set))) {
    results = cached_results.get();
  } else {
    // Cache is not available. Get token for each ID.
    ScanTokens(id_set, non_cached_results);
    results = &non_cached_results;
  }
  DCHECK(results != nullptr);

  RegisterReverseLookupResults(id_set, *results, callback);
}

void SystemDictionary::ScanTokens(const absl::btree_set<uint32_t>& id_set,
                                  ReverseLookupCache& cache) const {
  for (TokenScanIterator iter(codec_, token_array_); !iter.Done();
       iter.Next()) {
    const TokenScanIterator::Result& result = iter.Get();
    if (result.value_id < 0) {
      continue;
    }
    const uint32_t value_id = static_cast<uint32_t>(result.value_id);
    if (id_set.contains(value_id)) {
      ReverseLookupResult lookup_result;
      lookup_result.tokens_offset = result.tokens_offset;
      lookup_result.id_in_key_trie = result.index;
      cache.results_.emplace(value_id, lookup_result);
    }
  }
}

void SystemDictionary::RegisterReverseLookupResults(
    const absl::btree_set<uint32_t>& id_set, const ReverseLookupCache& cache,
    Callback* callback) const {
  const absl::Span<const uint8_t> tokens_data = token_array_.data();
  char buffer[LoudsTrie::kMaxDepth + 1];
  for (const uint32_t value_id : id_set) {
    const auto range = cache.results_.equal_range(value_id);
    for (auto result_itr = range.first; result_itr != range.second;
         ++result_itr) {
      const ReverseLookupResult& reverse_result = result_itr->second;
      // Guard against malformed reverse lookup offsets beyond tokens_data.
      if (reverse_result.tokens_offset >= tokens_data.size()) {
        DLOG(FATAL) << "ReverseLookupResult tokens_offset out of bounds: "
                    << "offset=" << reverse_result.tokens_offset
                    << " size=" << tokens_data.size();
        continue;
      }

      const absl::string_view encoded_key =
          key_trie_.RestoreKeyString(reverse_result.id_in_key_trie, buffer);
      const std::string tokens_key = codec_.DecodeKey(encoded_key);
      if (callback->OnKey(tokens_key) != Callback::TRAVERSE_CONTINUE) {
        continue;
      }
      for (TokenDecodeIterator iter(
               codec_, value_trie_, frequent_pos_, tokens_key,
               tokens_data.subspan(reverse_result.tokens_offset));
           !iter.Done(); iter.Next()) {
        const TokenInfo& token_info = iter.Get();
        if (token_info.token->attributes & Token::READING_CORRECTION ||
            token_info.id_in_value_trie < 0 ||
            static_cast<uint32_t>(token_info.id_in_value_trie) != value_id) {
          continue;
        }
        // Note: Do not std::move(*token_info.token). TokenDecodeIterator reuses
        // token_ across iterations for SAME_AS_PREV_VALUE.
        callback->OnToken(tokens_key, tokens_key, *token_info.token);
      }
    }
  }
}

}  // namespace dictionary
}  // namespace mozc
