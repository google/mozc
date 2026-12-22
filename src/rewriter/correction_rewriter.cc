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

#include "rewriter/correction_rewriter.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/container/serialized_string_array.h"
#include "base/japanese_util.h"
#include "base/util.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"


namespace mozc {

using ::mozc::converter::Attribute;
using ::mozc::converter::Candidate;

namespace {

bool HasTypedContentKey(const Segments& segments, size_t seg_idx,
                        const Candidate& candidate) {
  if (candidate.content_key.empty()) {
    return false;
  }
  const size_t span = candidate.effective_converted_segment_count();
  if (span == 1) {
    return absl::StartsWith(segments.conversion_segment(seg_idx).key(),
                            candidate.content_key);
  }
  const size_t end_seg =
      std::min(seg_idx + span, segments.conversion_segments_size());
  absl::string_view remaining = candidate.content_key;
  for (size_t i = seg_idx; i < end_seg; ++i) {
    const absl::string_view seg_key = segments.conversion_segment(i).key();
    if (remaining.size() <= seg_key.size()) {
      return absl::StartsWith(seg_key, remaining);
    }
    if (!absl::StartsWith(remaining, seg_key)) {
      return false;
    }
    remaining.remove_prefix(seg_key.size());
  }
  return false;
}

}  // namespace

// Returns "アボ*カ*ド" from {content_key=あぼがど, content_value=アボカド}
// It extracts the minimum span where the reading is different.
std::optional<std::string> CorrectionRewriter::GetDisplayValueForKatakana(
    const Candidate& candidate) const {
  return std::nullopt;
}

// Returns "巣(そう)窟" from {"巣窟", "すくつ", "そうくつ"}
// It extracts the minimum span where the reading is different.
std::optional<std::string>
CorrectionRewriter::GetDisplayValueForReadingCorrection(
    const ReadingCorrectionItem& item) const {
  using Alignment =
      std::vector<std::pair<absl::string_view, absl::string_view>>;

  const Alignment error_alignment =
      modules_.GetSupplementalModel().GetReadingAlignment(item.value,
                                                          item.error);
  const Alignment correction_alignment =
      modules_.GetSupplementalModel().GetReadingAlignment(item.value,
                                                          item.correction);

  auto fallback_result = [&]() {
    return absl::StrCat(item.value, "(", item.correction, ")");
  };

  // reading aligner is not available.
  // TODO(taku): Consider using fallback result when reading aligner is not
  // available.
  if (error_alignment.empty() || correction_alignment.empty()) {
    return std::nullopt;
  }

  if (error_alignment.size() != correction_alignment.size()) {
    return fallback_result();
  }

  // The maximum range where the per-character-readings are different.
  int diff_start = error_alignment.size();
  int diff_end = -1;
  for (int i = 0; i < error_alignment.size(); ++i) {
    if (error_alignment[i].second != correction_alignment[i].second) {
      diff_start = std::min(diff_start, i);
      diff_end = i;
    }
  }

  if (diff_end == -1) {
    return fallback_result();
  }

  std::string result;

  // [0, diff_start) have the same value.
  for (int i = 0; i < diff_start; ++i) {
    absl::StrAppend(&result, correction_alignment[i].first);
  }

  {
    // [diff_start, diff_end] are different.
    std::string diff_value, diff_key;
    for (int i = diff_start; i <= diff_end; ++i) {
      absl::StrAppend(&diff_value, correction_alignment[i].first);
      absl::StrAppend(&diff_key, correction_alignment[i].second);
    }
    absl::StrAppend(&result, diff_value, "(", diff_key, ")");
  }

  // (diff_end, last) have the same value.
  for (int i = diff_end + 1; i < correction_alignment.size(); ++i) {
    absl::StrAppend(&result, correction_alignment[i].first);
  }

  return result;
}

void CorrectionRewriter::SetCandidate(
    const ReadingCorrectionItem& item,
    commands::Request::DisplayValueCapability capability,
    Candidate* candidate) const {
  candidate->attributes |= Attribute::READING_CORRECTION;

  // Assigns display_value when the client supports it.
  // Try Katakana diff first so Katakana entries in reading_correction.tsv
  // (e.g., "サイゼリヤ") also get diff-highlighted ("サイゼリ*ヤ*").
  if (capability == commands::Request::PLAIN_TEXT) {
    std::optional<std::string> display_value =
        GetDisplayValueForKatakana(*candidate);
    if (!display_value.has_value() && !item.correction.empty()) {
      display_value = GetDisplayValueForReadingCorrection(item);
      if (display_value.has_value()) {
        absl::StrAppend(&*display_value, candidate->functional_value());
      }
    }

    if (display_value.has_value()) {
      candidate->display_value = std::move(display_value.value());
      candidate->description.clear();
      return;
    }
  }

  // The legacy description-based annotation.
  constexpr absl::string_view kDidYouMean = "もしかして";
  candidate->prefix = "→ ";
  if (item.correction.empty()) {
    candidate->description = absl::StrCat("<", kDidYouMean, ">");
  } else {
    candidate->description =
        absl::StrCat("<", kDidYouMean, ": ", item.correction, ">");
  }
}

bool CorrectionRewriter::LookupCorrection(
    const absl::string_view key, const absl::string_view value,
    std::vector<ReadingCorrectionItem>* results) const {
  CHECK(results);
  results->clear();

  using Iter = SerializedStringArray::const_iterator;
  std::pair<Iter, Iter> range =
      std::equal_range(error_array_.begin(), error_array_.end(), key);
  for (; range.first != range.second; ++range.first) {
    const absl::string_view v = value_array_[range.first.index()];
    if (value.empty() || value == v) {
      results->emplace_back(v, *range.first,
                            correction_array_[range.first.index()]);
    }
  }
  return !results->empty();
}

CorrectionRewriter::CorrectionRewriter(const engine::Modules& modules,
                                       absl::string_view value_array_data,
                                       absl::string_view error_array_data,
                                       absl::string_view correction_array_data)
    : modules_(modules) {
  DCHECK(SerializedStringArray::VerifyData(value_array_data));
  DCHECK(SerializedStringArray::VerifyData(error_array_data));
  DCHECK(SerializedStringArray::VerifyData(correction_array_data));
  value_array_.Set(value_array_data);
  error_array_.Set(error_array_data);
  correction_array_.Set(correction_array_data);
  DCHECK_EQ(value_array_.size(), error_array_.size());
  DCHECK_EQ(value_array_.size(), correction_array_.size());
}

bool CorrectionRewriter::Rewrite(const ConversionRequest& request,
                                 Segments* segments) const {
  if (!request.config().use_spelling_correction()) {
    return false;
  }

  bool modified = false;
  std::vector<ReadingCorrectionItem> results;

  const commands::Request::DisplayValueCapability capability =
      request.request().display_value_capability();

  for (size_t seg_idx = 0; seg_idx < segments->conversion_segments_size();
       ++seg_idx) {
    Segment& segment = *segments->mutable_conversion_segment(seg_idx);
    if (segment.candidates_size() == 0) {
      continue;
    }

    for (size_t j = 0; j < segment.candidates_size(); ++j) {
      // Check if the existing candidate is a corrected candidate.
      // In this case, update the candidate description.
      const converter::Candidate& candidate = segment.candidate(j);

      // Do not annotate untyped suffixes of user history candidates via table
      // lookup (e.g., "さい" -> "サイゼリヤ" from history "さいぜりあ").
      const bool skip_table_lookup =
          (candidate.attributes & Attribute::USER_HISTORY_PREDICTION) &&
          !HasTypedContentKey(*segments, seg_idx, candidate);
      if (!skip_table_lookup &&
          LookupCorrection(candidate.content_key, candidate.content_value,
                           &results)) {
        CHECK_GT(results.size(), 0);
        // results.size() should be 1, but we don't check it here.
        Candidate* mutable_candidate = segment.mutable_candidate(j);
        DCHECK(mutable_candidate);
        SetCandidate(results[0], capability, mutable_candidate);
        modified = true;
        continue;
      }

      // Handles the spelling correction defined in the system dictionary.
      // mostly they are Katakana to Katakana correction.
      if (candidate.attributes & Attribute::READING_CORRECTION) {
        // Sets empty correction item.
        SetCandidate(ReadingCorrectionItem{"", "", ""}, capability,
                     segment.mutable_candidate(j));
        modified = true;
        continue;
      }
    }

    // Add correction candidates that have the same key as the top candidate.
    //
    // TODO(taku): Want to calculate the position more accurately by
    // taking the emission cost into consideration.
    // The cost of mis-reading candidate can simply be obtained by adding
    // some constant penalty to the original emission cost.
    //
    // TODO(taku): In order to provide all miss reading corrections
    // defined in the tsv file, we want to add miss-read entries to
    // the system dictionary.
    const size_t kInsertPosition =
        std::min<size_t>(3, segment.candidates_size());
    const Candidate top_candidate = segment.candidate(0);
    // Do not insert or promote corrections when the top candidate's content_key
    // has not been fully typed yet (e.g., prefix prediction or user history).
    if (!HasTypedContentKey(*segments, seg_idx, top_candidate) ||
        !LookupCorrection(top_candidate.content_key, "", &results)) {
      continue;
    }
    // Entries in reading_correction.tsv are added to the system dictionary with
    // a high cost penalty (+2302), so they may be ranked low or cut off from
    // `segment`. Ensure each correction for `top_candidate.content_key` is
    // placed within `kInsertPosition` without duplicating an existing
    // candidate:
    // - If a READING_CORRECTION candidate with the same value already exists
    //   at a lower rank, promote it to `kInsertPosition`.
    // - If a non-READING_CORRECTION candidate with the same value already
    //   exists (e.g., from typing correction), keep it as-is without
    //   duplicating or adding READING_CORRECTION annotations.
    // - If no candidate with the same value exists in `segment`, insert a new
    //   READING_CORRECTION candidate at `kInsertPosition`.
    for (const ReadingCorrectionItem& result : results) {
      const std::string value =
          absl::StrCat(result.value, top_candidate.functional_value());
      int existing_index = -1;
      for (size_t j = 0; j < segment.candidates_size(); ++j) {
        if (segment.candidate(j).value == value) {
          existing_index = j;
          break;
        }
      }
      if (existing_index >= 0) {
        if ((segment.candidate(existing_index).attributes &
             Attribute::READING_CORRECTION) &&
            existing_index > kInsertPosition) {
          segment.move_candidate(existing_index, kInsertPosition);
          modified = true;
        }
        continue;
      }

      auto new_candidate = std::make_unique<Candidate>(top_candidate);
      DCHECK(new_candidate);
      new_candidate->key =
          absl::StrCat(result.error, top_candidate.functional_key());
      new_candidate->value = value;
      new_candidate->content_key = result.error;
      new_candidate->content_value = result.value;
      new_candidate->inner_segment_boundary.clear();
      SetCandidate(result, capability, new_candidate.get());

      segment.insert_candidate(kInsertPosition, std::move(new_candidate));
      modified = true;
    }
  }

  return modified;
}
}  // namespace mozc
