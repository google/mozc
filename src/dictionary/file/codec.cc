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

#include "dictionary/file/codec.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <ostream>
#include <string>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/bits.h"
#include "base/hash.h"
#include "base/vlog.h"
#include "dictionary/file/section.h"

namespace mozc {
namespace dictionary {
namespace filecodec_util {

void WriteInt32(int32_t value, std::ostream* ofs) {
  DCHECK(ofs);
  value = HostToLittle(value);
  ofs->write(reinterpret_cast<const char*>(&value), sizeof(value));
}

size_t RoundUp4(size_t length) {
  const size_t rem = (length % 4);
  return length + ((4 - rem) % 4);
}

void Pad4(int length, std::ostream* ofs) {
  DCHECK(ofs);
  for (int i = length; (i % 4) != 0; ++i) {
    (*ofs) << '\0';
  }
}
}  // namespace filecodec_util

void DictionaryFileCodec::WriteSections(
    absl::Span<const DictionaryFileSection> sections, std::ostream* ofs) const {
  DCHECK(ofs);
  WriteHeader(ofs);

  if (sections.size() == 4) {
    // In production, the number of sections equals 4.  In this case, write the
    // sections in the following deterministic order.  This order was determined
    // by random shuffle for engine version 24 but it's now made deterministic
    // to obsolete DictionaryFileCodec.
    for (size_t i : {0, 2, 1, 3}) {
      WriteSection(sections[i], ofs);
    }
  } else {
    // Some tests don't have four sections.  In this case, simply write sections
    // in given order.
    for (const auto& section : sections) {
      WriteSection(section, ofs);
    }
  }

  filecodec_util::WriteInt32(0, ofs);
}

void DictionaryFileCodec::WriteHeader(std::ostream* ofs) const {
  DCHECK(ofs);
  filecodec_util::WriteInt32(filemagic_, ofs);
  filecodec_util::WriteInt32(seed_, ofs);
}

void DictionaryFileCodec::WriteSection(const DictionaryFileSection& section,
                                       std::ostream* ofs) const {
  DCHECK(ofs);
  absl::string_view name = section.name;
  absl::string_view image = section.image;
  // name should be encoded
  // uint64_t needs just 8 bytes.
  DCHECK_EQ(8, name.size());
  if (MOZC_VLOG_IS_ON(1)) {
    LOG(INFO) << "section=" << absl::CHexEscape(name)
              << " length=" << image.size();
  }
  filecodec_util::WriteInt32(image.size(), ofs);
  ofs->write(name.data(), name.size());
  ofs->write(image.data(), image.size());
  filecodec_util::Pad4(image.size(), ofs);
}

std::string DictionaryFileCodec::GetSectionName(absl::string_view name) const {
  MOZC_VLOG(1) << "seed\t" << seed_;
  // Stored little-endian, as the section names are compared byte by byte.
  const uint64_t name_fp = HostToLittle(LegacyFingerprintWithSeed(name, seed_));
  const std::string fp_string(reinterpret_cast<const char*>(&name_fp),
                              sizeof(name_fp));
  if (MOZC_VLOG_IS_ON(1)) {
    MOZC_VLOG(1) << "Section name for " << name << ": "
                 << absl::CHexEscape(fp_string);
  }
  return fp_string;
}

absl::Status DictionaryFileCodec::ReadSections(
    absl::string_view image,
    std::vector<DictionaryFileSection>* sections) const {
  DCHECK(sections);
  // At least 12 bytes (3 * int32_t) are required.
  if (image.size() < 12) {
    return absl::FailedPreconditionError(absl::StrCat(
        "codec.cc: Insufficient data size: ", image.size(), " bytes"));
  }
  // The image must be aligned at 32-bit boundary.
  if (reinterpret_cast<std::uintptr_t>(image.data()) % 4 != 0) {
    return absl::FailedPreconditionError(
        absl::StrCat("codec.cc: memory block of size ", image.size(),
                     " is not aligned at 32-bit boundary"));
  }
  // The current position at which data is read.
  const char* ptr = image.data();
  const char* const image_end = image.data() + image.size();

  const int32_t filemagic = LittleToHost(LoadUnalignedAdvance<int32_t>(ptr));
  if (filemagic != filemagic_) {
    return absl::FailedPreconditionError(absl::StrCat(
        "codec.cc: Invalid dictionary file magic. Expected: ", filemagic_,
        " Actual: ", filemagic));
  }
  seed_ = LittleToHost(LoadUnalignedAdvance<int32_t>(ptr));
  for (int section_index = 0;; ++section_index) {
    // Each section has the following format:
    // +-----------+-------------+-----------------+---------------+
    // |  int32_t  |   char[8]   | char[data_size] | up to 3 bytes |
    // | data_size | fingerprint |      data       |   padding     |
    // +-----------+-------------+-----------------+---------------+
    // ^                         <- - - - padded_data_size - - - - >
    // ptr points to here now.
    if (std::distance(ptr, image_end) < 4) {
      return absl::OutOfRangeError(absl::StrCat(
          "codec.cc: Section ", section_index,
          ": Insufficient image to read data_size(4 bytes), available size = ",
          std::distance(ptr, image_end)));
    }
    const int32_t data_size = LittleToHost(LoadUnalignedAdvance<int32_t>(ptr));
    if (data_size == 0) {  // The end marker written in WriteSections().
      break;
    }
    if (data_size < 0) {
      return absl::OutOfRangeError(absl::StrCat(
          "codec.cc: Section ", section_index,
          ": Negative data_size = ", data_size));
    }
    // Validate remaining bytes before advancing pointers. Note that |ptr|
    // currently points to the beginning of fingerprint.
    constexpr size_t kFingerprintByteLength = 8;
    const size_t remaining = static_cast<size_t>(image_end - ptr);
    const size_t padded_data_size =
        filecodec_util::RoundUp4(static_cast<size_t>(data_size));
    if (remaining < kFingerprintByteLength ||
        padded_data_size > remaining - kFingerprintByteLength) {
      return absl::OutOfRangeError(absl::StrCat(
          "codec.cc: Section ", section_index,
          ": Read pointer will pass the end: required_size=",
          static_cast<uint64_t>(kFingerprintByteLength) + padded_data_size,
          ", remaining=", remaining, ", image_size=", image.size()));
    }
    const std::string fingerprint(ptr, kFingerprintByteLength);
    ptr += kFingerprintByteLength;
    if (MOZC_VLOG_IS_ON(1)) {
      LOG(INFO) << "section=" << absl::CHexEscape(fingerprint)
                << " data_size=" << data_size;
    }
    // Add a section with data and fingerprint.  Note that the data size is
    // |data_size| but |ptr| is advanced by |padded_data_size| to skip padding
    // bytes at the end.
    sections->emplace_back(absl::string_view(ptr, data_size), fingerprint);
    ptr += padded_data_size;
  }
  if (ptr != image_end) {
    return absl::FailedPreconditionError(
        absl::StrCat("codec.cc: ", image_end - ptr, " bytes remaining out of ",
                     image.size()));
  }
  return absl::Status();
}

}  // namespace dictionary
}  // namespace mozc
