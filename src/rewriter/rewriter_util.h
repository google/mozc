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

#ifndef MOZC_REWRITER_REWRITER_UTIL_H_
#define MOZC_REWRITER_REWRITER_UTIL_H_

#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/strings/string_view.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "request/conversion_request.h"

namespace mozc {

class RewriterUtil {
 public:
  struct CandidateSpec {
    absl::string_view key;
    // When unset, `content_key` defaults to `key`. Pass explicitly when
    // copying a distinct (or empty) `content_key` from an existing candidate.
    std::optional<absl::string_view> content_key = std::nullopt;
    absl::string_view value;
    absl::string_view description;
    uint16_t lid = 0;
    uint16_t rid = 0;
    int32_t cost = 0;
    uint32_t attributes = 0;
    uint32_t converted_segment_count = 1;
    converter::Candidate::Category category =
        converter::Candidate::DEFAULT_CATEGORY;
  };

  // Inserts a new candidate populated from `spec` into `segment` at
  // `std::min(insert_pos, segment->candidates_size())` and returns it.
  static converter::Candidate* InsertCandidate(Segment* segment,
                                               size_t insert_pos,
                                               const CandidateSpec& spec);

  // Calculates the inserting position so that we can keep the candidates from
  // user history predictor.
  // Note:
  // Rewriters can be called not only after converter, but also after
  // predictors.
  static size_t CalculateInsertPosition(const Segment& segment, size_t offset);

  // Returns true if a rewriter can insert a full-conversion candidate into
  // `segments.conversion_segment(0)` covering all conversion segments.
  // Returns false if there are no conversion segments, if segment 0 is already
  // `FIXED_VALUE`, or if there are multiple conversion segments when
  // `enable_multi_segment_candidate` is disabled or segments have been resized.
  static bool CanRewriteWholeConversion(const ConversionRequest& request,
                                        const Segments& segments);

 private:
  RewriterUtil() = delete;
  virtual ~RewriterUtil() = delete;
};

}  // namespace mozc

#endif  // MOZC_REWRITER_REWRITER_UTIL_H_
