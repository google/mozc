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

#include <string>

#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "protocol/commands.pb.h"
#include "request/conversion_request.h"
#include "testing/gunit.h"

namespace mozc {
namespace {

void AddCandidate(const absl::string_view key, const absl::string_view value,
                  Segment* segment) {
  converter::Candidate* candidate = segment->push_back_candidate();
  candidate->key = std::string(key);
  candidate->value = std::string(value);
}

TEST(RewriterUtilTest, CalculateInsertPositionTest_UserHistory) {
  Segment segment;
  for (int i = 0; i < 5; ++i) {
    AddCandidate(absl::StrFormat("key%d", i), absl::StrFormat("value%d", i),
                 &segment);
  }

  for (int i = 0; i < 3; ++i) {
    segment.mutable_candidate(i)->attributes =
        converter::Attribute::USER_HISTORY_PREDICTION;
  }

  EXPECT_EQ(RewriterUtil::CalculateInsertPosition(segment, 0), 3);
  EXPECT_EQ(RewriterUtil::CalculateInsertPosition(segment, 1), 4);
  EXPECT_EQ(RewriterUtil::CalculateInsertPosition(segment, 2), 5);
  EXPECT_EQ(RewriterUtil::CalculateInsertPosition(segment, 3), 5);
}

TEST(RewriterUtilTest, CalculateInsertPositionTest_NoUserHistory) {
  Segment segment;
  for (int i = 0; i < 5; ++i) {
    AddCandidate(absl::StrFormat("key%d", i), absl::StrFormat("value%d", i),
                 &segment);
  }

  EXPECT_EQ(RewriterUtil::CalculateInsertPosition(segment, 0), 0);
  EXPECT_EQ(RewriterUtil::CalculateInsertPosition(segment, 1), 1);
  EXPECT_EQ(RewriterUtil::CalculateInsertPosition(segment, 5), 5);
  EXPECT_EQ(RewriterUtil::CalculateInsertPosition(segment, 6), 5);
}

TEST(RewriterUtilTest, CanRewriteWholeConversion) {
  const ConversionRequest default_request = ConversionRequestBuilder().Build();
  commands::Request multi_request_proto;
  multi_request_proto.mutable_decoder_experiment_params()
      ->set_enable_multi_segment_candidate(true);
  const ConversionRequest multi_request =
      ConversionRequestBuilder().SetRequest(multi_request_proto).Build();

  {
    // Empty conversion segments.
    Segments segments;
    EXPECT_FALSE(
        RewriterUtil::CanRewriteWholeConversion(default_request, segments));
    EXPECT_FALSE(
        RewriterUtil::CanRewriteWholeConversion(multi_request, segments));
  }
  {
    // Single FREE segment (even if resized).
    Segments segments;
    segments.add_segment()->set_key("1+1=");
    EXPECT_TRUE(
        RewriterUtil::CanRewriteWholeConversion(default_request, segments));
    EXPECT_TRUE(
        RewriterUtil::CanRewriteWholeConversion(multi_request, segments));

    segments.set_resized(true);
    EXPECT_TRUE(
        RewriterUtil::CanRewriteWholeConversion(default_request, segments));
    EXPECT_TRUE(
        RewriterUtil::CanRewriteWholeConversion(multi_request, segments));
  }
  {
    // Single FIXED_VALUE segment.
    Segments segments;
    Segment* seg = segments.add_segment();
    seg->set_key("1+1=");
    seg->set_segment_type(Segment::FIXED_VALUE);
    EXPECT_FALSE(
        RewriterUtil::CanRewriteWholeConversion(default_request, segments));
    EXPECT_FALSE(
        RewriterUtil::CanRewriteWholeConversion(multi_request, segments));
  }
  {
    // Multiple FREE segments.
    Segments segments;
    segments.add_segment()->set_key("1+");
    segments.add_segment()->set_key("1=");
    EXPECT_FALSE(
        RewriterUtil::CanRewriteWholeConversion(default_request, segments));
    EXPECT_TRUE(
        RewriterUtil::CanRewriteWholeConversion(multi_request, segments));

    // Multiple segments with resized() == true.
    segments.set_resized(true);
    EXPECT_FALSE(
        RewriterUtil::CanRewriteWholeConversion(multi_request, segments));
  }
  {
    // Multiple segments with segment 0 as FIXED_VALUE.
    Segments segments;
    Segment* seg0 = segments.add_segment();
    seg0->set_key("1+");
    seg0->set_segment_type(Segment::FIXED_VALUE);
    segments.add_segment()->set_key("1=");
    EXPECT_FALSE(
        RewriterUtil::CanRewriteWholeConversion(multi_request, segments));
  }
}

TEST(RewriterUtilTest, InsertCandidateDefaultsAndClamping) {
  Segment segment;
  AddCandidate("k0", "v0", &segment);

  // Out-of-bounds insert_pos clamps to segment.candidates_size().
  converter::Candidate* c =
      RewriterUtil::InsertCandidate(&segment, 100,
                                    {
                                        .key = "key",
                                        .value = "val",
                                        .description = "desc",
                                        .lid = 12,
                                        .rid = 34,
                                        .cost = 567,
                                        .attributes =
                                            converter::Attribute::NO_LEARNING,
                                    });
  ASSERT_EQ(segment.candidates_size(), 2);
  EXPECT_EQ(&segment.candidate(1), c);
  EXPECT_EQ(c->key, "key");
  EXPECT_EQ(c->content_key, "key");
  EXPECT_EQ(c->value, "val");
  EXPECT_EQ(c->content_value, "val");
  EXPECT_EQ(c->description, "desc");
  EXPECT_EQ(c->lid, 12);
  EXPECT_EQ(c->rid, 34);
  EXPECT_EQ(c->cost, 567);
  EXPECT_EQ(c->attributes, converter::Attribute::NO_LEARNING);
  EXPECT_EQ(c->converted_segment_count, 1);
  EXPECT_EQ(c->category, converter::Candidate::DEFAULT_CATEGORY);
}

TEST(RewriterUtilTest, InsertCandidateMiddleAndExplicitContentKey) {
  Segment segment;
  AddCandidate("k0", "v0", &segment);
  AddCandidate("k1", "v1", &segment);

  converter::Candidate* mid = RewriterUtil::InsertCandidate(
      &segment, 1,
      {
          .key = "key",
          .content_key = "",
          .value = "val",
          .converted_segment_count = 3,
          .category = converter::Candidate::SYMBOL,
      });
  ASSERT_EQ(segment.candidates_size(), 3);
  EXPECT_EQ(&segment.candidate(1), mid);
  EXPECT_EQ(mid->key, "key");
  EXPECT_EQ(mid->content_key, "");
  EXPECT_EQ(mid->converted_segment_count, 3);
  EXPECT_EQ(mid->category, converter::Candidate::SYMBOL);
}

}  // namespace
}  // namespace mozc
