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

#include "converter/connector.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/bits.h"

namespace mozc {
namespace {

constexpr uint16_t kConnectorMagicNumber = 0xCDAB;
constexpr uint8_t kInvalid1ByteCostValue = 255;
constexpr uint32_t kCacheSize = 1024;
constexpr uint32_t kCacheHashMask = kCacheSize - 1;

static_assert((kCacheSize & kCacheHashMask) == 0,
              "kCacheSize must be power of 2.");

// The number of consecutive compact bits that a chunk bit represents.
constexpr uint32_t kChunkWidth = 8;

absl::Status IsMemoryAligned32(const void* ptr) {
  const auto addr = reinterpret_cast<std::uintptr_t>(ptr);
  const auto alignment = addr % 4;
  if (alignment != 0) {
    return absl::FailedPreconditionError(
        absl::StrCat("Aligned at ", alignment, " byte"));
  }
  return absl::Status();
}

// Data stored in the first 8 bytes of the connection data.
struct Metadata {
  static constexpr size_t kByteSize = 8;

  uint16_t magic = std::numeric_limits<uint16_t>::max();
  uint16_t resolution = std::numeric_limits<uint16_t>::max();
  uint16_t rsize = std::numeric_limits<uint16_t>::max();
  uint16_t lsize = std::numeric_limits<uint16_t>::max();

  // The number of valid bits in a chunk. Each bit is bitwise-or of
  // consecutive 8-bits.
  size_t NumChunkBits() const {
    return (lsize + kChunkWidth - 1) / kChunkWidth;
  }

  // Then calculate the actual size of chunk in bytes, which is aligned to
  // 32-bits boundary.
  size_t ChunkBitsSize() const { return (NumChunkBits() + 31) / 32 * 4; }

  // True if value is quantized to 1 byte.
  bool Use1ByteValue() const { return resolution != 1; }

  // Number of elements in the default cost array.
  size_t DefaultCostArraySize() const { return rsize + (rsize & 1); }

  std::string DebugString() const {
    return absl::StrCat("Metadata{magic: ", magic, ", resolution: ", resolution,
                        ", rsize: ", rsize, ", lsize: ", lsize, "}");
  }
};

absl::StatusOr<Metadata> ParseMetadata(const char* connection_data,
                                       size_t connection_size) {
  if (connection_size < Metadata::kByteSize) {
    const std::string data =
        absl::CHexEscape(absl::string_view(connection_data, connection_size));
    return absl::FailedPreconditionError(absl::StrCat(
        "connector.cc: At least ", Metadata::kByteSize,
        " bytes expected.  Bytes: '", data, "' (", connection_size, " bytes)"));
  }
  Metadata metadata;
  metadata.magic = LittleToHost(LoadUnaligned<uint16_t>(connection_data));
  metadata.resolution =
      LittleToHost(LoadUnaligned<uint16_t>(connection_data + 2));
  metadata.rsize = LittleToHost(LoadUnaligned<uint16_t>(connection_data + 4));
  metadata.lsize = LittleToHost(LoadUnaligned<uint16_t>(connection_data + 6));

  if (metadata.magic != kConnectorMagicNumber) {
    return absl::FailedPreconditionError(absl::StrCat(
        "connector.cc: Unexpected magic number. Expected: ",
        kConnectorMagicNumber, " Actual: ", metadata.DebugString()));
  }
  if (metadata.lsize != metadata.rsize) {
    return absl::FailedPreconditionError(absl::StrCat(
        "connector.cc: Matrix is not square: ", metadata.DebugString()));
  }
  return metadata;
}

}  // namespace

void Connector::Row::Init(absl::Span<const uint8_t> chunk_bits,
                          absl::Span<const uint8_t> compact_bits,
                          absl::Span<const uint8_t> values) {
  chunk_bits_index_.set_data(chunk_bits);
  compact_bits_index_.set_data(compact_bits);
  values_ = values;
}

absl::Span<uint16_t> Connector::Row::BuildIndex(absl::Span<uint16_t> index) {
  index = chunk_bits_index_.BuildIndex(index);
  return compact_bits_index_.BuildIndex(index);
}

absl::Span<uint16_t> Connector::Row::RankBitVector::BuildIndex(
    absl::Span<uint16_t> index) {
  const absl::Span<uint16_t> rank = index.first(IndexSize());
  uint32_t num_bits = 0;
  for (size_t i = 0; i < rank.size(); ++i) {
    rank[i] = num_bits;
    num_bits += std::popcount(LoadUnaligned<Word>(&data_[sizeof(Word) * i]));
  }
  rank_index_ = rank.data();
  return index.subspan(rank.size());
}

std::optional<uint16_t> Connector::Row::GetValue(uint16_t index,
                                                 bool use_1byte_value) const {
  const std::optional<int> chunk_rank =
      chunk_bits_index_.Rank1IfSet(index / kChunkWidth);
  if (!chunk_rank.has_value()) {
    return std::nullopt;
  }
  const std::optional<int> compact_rank = compact_bits_index_.Rank1IfSet(
      *chunk_rank * kChunkWidth + index % kChunkWidth);
  if (!compact_rank.has_value()) {
    return std::nullopt;
  }
  const int value_position = *compact_rank;
  uint16_t value;
  if (use_1byte_value) {
    value = values_[value_position];
    if (value == kInvalid1ByteCostValue) {
      value = kInvalidCost;
    }
  } else {
    value = LittleToHost(
        LoadUnaligned<uint16_t>(&values_[sizeof(uint16_t) * value_position]));
  }
  return value;
}

absl::StatusOr<Connector> Connector::Create(absl::string_view connection_data) {
  Connector connector;
  absl::Status status = connector.Init(connection_data);
  if (!status.ok()) {
    return status;
  }
  return connector;
}

absl::Status Connector::Init(absl::string_view connection_data) {
  cache_ = std::make_unique<cache_t>(kCacheSize);
  // Zero-initialized cache slots have lower 32-bit key 0, which collides only
  // with (rid=0, lid=0) in bucket 0. Seed bucket 0 with key 0xffffffffu, which
  // hashes to a non-zero bucket and therefore never matches in bucket 0.
  static_assert(((3 * uint32_t{0xffff} + uint32_t{0xffff}) & kCacheHashMask) !=
                0);
  (*cache_)[0].store(~uint64_t{0}, std::memory_order_relaxed);

  absl::StatusOr<Metadata> metadata =
      ParseMetadata(connection_data.data(), connection_data.size());
  if (!metadata.ok()) {
    return std::move(metadata).status();
  }
  resolution_ = metadata->resolution;
  use_1byte_value_ = metadata->Use1ByteValue();

  // Set the read location to the metadata end.
  const char* ptr = connection_data.data() + Metadata::kByteSize;
  const char* data_end = connection_data.data() + connection_data.size();

  const auto& gen_debug_info = [connection_data,
                                &metadata](const char* ptr) -> std::string {
    return absl::StrCat(metadata->DebugString(),
                        ", Reader{location: ", ptr - connection_data.data(),
                        ", datasize: ", connection_data.size(), "}");
  };

  // A helper macro to check if the array is aligned at 32-bit boundary.  If
  // false, return the error.
#define VALIDATE_ALIGNMENT(array)                                   \
  do {                                                              \
    const auto status = IsMemoryAligned32((array));                 \
    if (status.ok()) {                                              \
      break;                                                        \
    }                                                               \
    return absl::FailedPreconditionError(absl::StrCat(              \
        "connector.cc:", __LINE__, ": ", gen_debug_info(ptr),       \
        ": " #array " is not 32-bit aligned: ", status.message())); \
  } while (false)

  // A helper macro to check if the data range [ptr, ptr + num_bytes) is not
  // out-of-range.
#define VALIDATE_SIZE(ptr, num_bytes, ...)                               \
  do {                                                                   \
    const auto* p = reinterpret_cast<const char*>(ptr);                  \
    const std::ptrdiff_t remaining = data_end - p;                       \
    if (remaining >= num_bytes) {                                        \
      break;                                                             \
    }                                                                    \
    return absl::OutOfRangeError(absl::StrCat(                           \
        "connector.cc", __LINE__, ": ", gen_debug_info(p),               \
        ": Tried to read past-the-end from " #ptr ".  Required bytes: ", \
        num_bytes, ", remaining: ", remaining, ": ", __VA_ARGS__));      \
  } while (false)

  // Read default cost array and move the read pointer.
  default_cost_ = reinterpret_cast<const uint16_t*>(ptr);
  // Each element of default cost array is 2 bytes.
  const size_t default_cost_size = metadata->DefaultCostArraySize() * 2;
  VALIDATE_SIZE(default_cost_, default_cost_size, "Default cost");
  VALIDATE_ALIGNMENT(default_cost_);
  ptr += default_cost_size;

  const size_t chunk_bits_size = metadata->ChunkBitsSize();
  const uint16_t rsize = metadata->rsize;
  rows_.resize(rsize);
  for (size_t i = 0; i < rsize; ++i) {
    // Each row is formatted as follows:
    // +-------------------+-------------+------------+------------+-----------+
    // |     uint16_t      |  uint16_t   | uint8_t[]  | uint8_t[]  | uint8_t[] |
    // | compact_bits_size | values_size | chunk_bits |compact_bits| values    |
    // +-------------------+-------------+------------+------------+-----------+
    // ^
    // |ptr| points to here now.  Every uint8_t[] block needs to be aligned at
    // 32-bit boundary.
    VALIDATE_SIZE(ptr, 2, "Compact bits size of row ", i, "/", rsize);
    const uint16_t compact_bits_size =
        LittleToHost(LoadUnaligned<uint16_t>(ptr));
    ptr += 2;

    VALIDATE_SIZE(ptr, 2, "Values size of row ", i, "/", rsize);
    const uint16_t values_size = LittleToHost(LoadUnaligned<uint16_t>(ptr));
    ptr += 2;

    VALIDATE_SIZE(ptr, chunk_bits_size, "Chunk bits of row ", i, "/", rsize);
    const uint8_t* chunk_bits = reinterpret_cast<const uint8_t*>(ptr);
    VALIDATE_ALIGNMENT(chunk_bits);
    ptr += chunk_bits_size;

    VALIDATE_SIZE(ptr, compact_bits_size, "Compact bits of row ", i, "/",
                  rsize);
    const uint8_t* compact_bits = reinterpret_cast<const uint8_t*>(ptr);
    VALIDATE_ALIGNMENT(compact_bits);
    ptr += compact_bits_size;

    VALIDATE_SIZE(ptr, values_size, "Values of row ", i, "/", rsize);
    const uint8_t* values = reinterpret_cast<const uint8_t*>(ptr);
    VALIDATE_ALIGNMENT(values);
    ptr += values_size;

    // RankBitVector accesses compact_bits in 32-bit Word units, so
    // compact_bits_size must be a multiple of 4 bytes.
    if (compact_bits_size % sizeof(uint32_t) != 0) {
      return absl::FailedPreconditionError(
          absl::StrCat("connector.cc:", __LINE__, ": ", gen_debug_info(ptr),
                       ": compact_bits_size (", compact_bits_size,
                       ") must be a multiple of 4 at row ", i));
    }

    // Each set bit in chunk_bits corresponds to kChunkWidth (8) bits in
    // compact_bits; verify compact_bits is large enough to prevent
    // out-of-bounds reads in RankBitVector::Rank1IfSet().
    size_t num_chunks = 0;
    for (size_t offset = 0; offset < chunk_bits_size;
         offset += sizeof(uint32_t)) {
      num_chunks += std::popcount(LoadUnaligned<uint32_t>(chunk_bits + offset));
    }
    if (num_chunks * kChunkWidth > static_cast<size_t>(compact_bits_size) * 8) {
      return absl::FailedPreconditionError(absl::StrCat(
          "connector.cc:", __LINE__, ": ", gen_debug_info(ptr),
          ": compact_bits_size (", compact_bits_size, ") is too small for ",
          num_chunks, " chunks at row ", i));
    }

    // Each set bit in compact_bits indexes one entry in values (1 or 2 bytes);
    // verify values_size is large enough to prevent out-of-bounds reads in
    // Row::GetValue().
    size_t num_values = 0;
    for (size_t offset = 0; offset < compact_bits_size;
         offset += sizeof(uint32_t)) {
      num_values +=
          std::popcount(LoadUnaligned<uint32_t>(compact_bits + offset));
    }
    const size_t required_values_size =
        num_values * (use_1byte_value_ ? sizeof(uint8_t) : sizeof(uint16_t));
    if (required_values_size > values_size) {
      return absl::FailedPreconditionError(
          absl::StrCat("connector.cc:", __LINE__, ": ", gen_debug_info(ptr),
                       ": values_size (", values_size, ") is too small for ",
                       num_values, " values at row ", i));
    }

    rows_[i].Init(absl::MakeConstSpan(chunk_bits, chunk_bits_size),
                  absl::MakeConstSpan(compact_bits, compact_bits_size),
                  absl::MakeConstSpan(values, values_size));
  }
  VALIDATE_SIZE(ptr, 0, "Data end");

  // Allocate the storage for the rank indices of all rows at once, exactly as
  // large as needed, and build them.
  size_t index_size = 0;
  for (const Row& row : rows_) {
    index_size += row.IndexSize();
  }
  rank_index_storage_ = std::make_unique<uint16_t[]>(index_size);
  absl::Span<uint16_t> index(rank_index_storage_.get(), index_size);
  for (Row& row : rows_) {
    index = row.BuildIndex(index);
  }
  DCHECK(index.empty());
  return absl::Status();

#undef VALIDATE_ALIGNMENT
#undef VALIDATE_SIZE
}

int Connector::GetTransitionCost(uint16_t rid, uint16_t lid) const {
  // Note:
  // This function is called very frequently and has a significant impact on
  // execution time. When making any modifications, please conduct a performance
  // analysis.

  const uint32_t index = (static_cast<uint32_t>(rid) << 16) | lid;
  const uint32_t bucket =
      (3 * static_cast<uint32_t>(rid) + lid) & kCacheHashMask;
  // The above value is equivalent to (3 * rid + lid) % kCacheSize;
  // because cache_size_ is the power of 2.
  // Multiplying '3' makes the conversion speed faster.
  // The result hash value becomes reasonably random.

  // don't care the memory order. atomic access is only required.
  // Upper 32bits stores the value-cost, lower 32 bits the index.
  const uint64_t cv = (*cache_)[bucket].load(std::memory_order_relaxed);
  if (static_cast<uint32_t>(cv) == index) {
    return static_cast<int>(cv >> 32);
  }
  const int value = LookupCost(rid, lid);
  (*cache_)[bucket].store(static_cast<uint64_t>(value) << 32 | index,
                          std::memory_order_relaxed);

  return value;
}

int Connector::LookupCost(uint16_t rid, uint16_t lid) const {
  // rid and lid come from dictionary tokens rather than connection_data, so
  // they are not covered by Connector::Init's load-time validation.
  if (std::max(rid, lid) >= rows_.size()) [[unlikely]] {
    return kInvalidCost;
  }
  std::optional<uint16_t> value = rows_[rid].GetValue(lid, use_1byte_value_);
  if (!value.has_value()) {
    return LittleToHost(default_cost_[rid]);
  }
  // kInvalidCost is stored as is regardless of the resolution, so it must not
  // be scaled.
  if (*value == kInvalidCost) {
    return kInvalidCost;
  }
  return *value * resolution_;
}

}  // namespace mozc
