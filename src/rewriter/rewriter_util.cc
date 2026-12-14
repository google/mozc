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

#include "rewriter/rewriter_util.h"

#include <algorithm>
#include <cstddef>

#include "absl/log/check.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "protocol/commands.pb.h"
#include "request/conversion_request.h"

namespace mozc {

converter::Candidate* RewriterUtil::InsertCandidate(Segment* segment,
                                                    size_t insert_pos,
                                                    const CandidateSpec& spec) {
  DCHECK(segment);
  const size_t offset = std::min(insert_pos, segment->candidates_size());
  converter::Candidate* c = segment->insert_candidate(static_cast<int>(offset));
  DCHECK(c);
  c->lid = spec.lid;
  c->rid = spec.rid;
  c->cost = spec.cost;
  c->key = spec.key;
  c->content_key = spec.content_key.value_or(spec.key);
  c->value = spec.value;
  c->content_value = spec.value;
  c->attributes |= spec.attributes;
  c->description = spec.description;
  c->converted_segment_count = spec.converted_segment_count;
  c->category = spec.category;
  return c;
}

// Candidates from user history: "h"
// Other existing candidates : "o"
// Inserting candidates from the rewriter: "R"
// The number of inserting "R": 2
// offset: 2
//
// The output candidates would be:
// [o, o, R, R, o, o, o, o, ...]
// [h, o, o, R, R, o, o, o, ...]
// [h, h, o, o, R, R, o, o, ...]
// [h, h, h, o, o, R, R, o, ...]
// [h, h, h, h, o, o, R, R  ...]
// For the number of history candidates.
size_t RewriterUtil::CalculateInsertPosition(const Segment& segment,
                                             size_t offset) {
  size_t existing_history_candidates_num = 0;
  for (int i = 0; i < segment.candidates_size(); ++i) {
    // Assume that the user history prediction candidates are inserted
    // sequentially from top.
    if (segment.candidate(i).attributes &
        converter::Attribute::USER_HISTORY_PREDICTION) {
      ++existing_history_candidates_num;
    } else if (existing_history_candidates_num > 0) {
      break;
    }
  }
  return std::min(offset + existing_history_candidates_num,
                  segment.candidates_size());
}

bool RewriterUtil::CanRewriteWholeConversion(const ConversionRequest& request,
                                             const Segments& segments) {
  const size_t segments_size = segments.conversion_segments_size();
  if (segments_size == 0) {
    return false;
  }
  if (segments.conversion_segment(0).segment_type() == Segment::FIXED_VALUE) {
    return false;
  }
  const bool enable_multi_segment = request.request()
                                        .decoder_experiment_params()
                                        .enable_multi_segment_candidate();
  if (segments_size > 1 && (!enable_multi_segment || segments.resized())) {
    return false;
  }
  return true;
}

}  // namespace mozc
