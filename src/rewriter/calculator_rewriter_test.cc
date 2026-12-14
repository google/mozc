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

#include "rewriter/calculator_rewriter.h"

#include <cstddef>
#include <optional>
#include <string>

#include "absl/log/check.h"
#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "config/config_handler.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "converter/segments_matchers.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace {

void AddCandidate(const absl::string_view key, const absl::string_view value,
                  Segment* segment) {
  converter::Candidate* candidate = segment->add_candidate();
  candidate->value = std::string(value);
  candidate->content_value = std::string(value);
  candidate->content_key = std::string(key);
}

void AddSegment(const absl::string_view key, const absl::string_view value,
                Segments* segments) {
  Segment* segment = segments->push_back_segment();
  segment->set_key(key);
  AddCandidate(key, value, segment);
}

void SetSegment(const absl::string_view key, const absl::string_view value,
                Segments* segments) {
  segments->Clear();
  AddSegment(key, value, segments);
}

constexpr char kCalculationDescription[] = "計算結果";

bool ContainsCalculatedResult(const converter::Candidate& candidate) {
  return absl::StrContains(candidate.description, kCalculationDescription);
}

// If the segment has a candidate which was inserted by CalculatorRewriter,
// then return its index. Otherwise return -1.
int GetIndexOfCalculatedCandidate(const Segments& segments) {
  CHECK_GE(segments.segments_size(), 1);
  for (size_t i = 0; i < segments.segment(0).candidates_size(); ++i) {
    const converter::Candidate& candidate = segments.segment(0).candidate(i);
    if (ContainsCalculatedResult(candidate)) {
      return i;
    }
  }
  return -1;
}

}  // namespace

class CalculatorRewriterTest : public testing::TestWithTempUserProfile {
 protected:
  static bool InsertCandidate(const CalculatorRewriter& calculator_rewriter,
                              const absl::string_view key,
                              const absl::string_view value,
                              size_t converted_segment_count, size_t insert_pos,
                              Segment* segment) {
    return calculator_rewriter.InsertCandidate(
        key, value, converted_segment_count, insert_pos, segment);
  }

  static ConversionRequest ConvReq(const config::Config& config,
                                   const commands::Request& request,
                                   absl::string_view key = "") {
    return ConversionRequestBuilder()
        .SetConfig(config)
        .SetRequest(request)
        .SetKey(key)
        .Build();
  }

  void SetUp() override {
    request_.Clear();
    config::ConfigHandler::GetDefaultConfig(&config_);
    config_.set_use_calculator(true);
  }

  commands::Request request_;
  config::Config config_;
};

TEST_F(CalculatorRewriterTest, InsertCandidateTest) {
  CalculatorRewriter calculator_rewriter;

  {
    Segment segment;
    segment.set_key("key");
    // Insertion should be failed if segment has no candidate beforehand
    EXPECT_FALSE(
        InsertCandidate(calculator_rewriter, "key", "value", 1, 0, &segment));
  }

  converter::Candidate expected;
  expected.value = "value";
  expected.key = "key";
  expected.content_key = "key";
  expected.content_value = "value";
  expected.attributes = converter::Attribute::NO_LEARNING |
                        converter::Attribute::NO_VARIANTS_EXPANSION;
  expected.description = kCalculationDescription;

  // Test insertion at each position of candidates list
  for (int i = 0; i <= 2; ++i) {
    Segment segment;
    segment.set_key("key");
    AddCandidate("key", "test", &segment);
    AddCandidate("key", "test2", &segment);
    segment.mutable_candidate(0)->lid = 1;
    segment.mutable_candidate(0)->rid = 2;
    segment.mutable_candidate(0)->cost = 100;
    segment.mutable_candidate(1)->lid = 3;
    segment.mutable_candidate(1)->rid = 4;
    segment.mutable_candidate(1)->cost = 200;

    ASSERT_TRUE(
        InsertCandidate(calculator_rewriter, "key", "value", 1, i, &segment));
    ASSERT_GT(segment.candidates_size(), i);
    converter::Candidate expected_for_pos = expected;
    if (i == 0) {
      expected_for_pos.lid = 1;
      expected_for_pos.rid = 2;
      expected_for_pos.cost = 100;
    } else {
      expected_for_pos.lid = 3;
      expected_for_pos.rid = 4;
      expected_for_pos.cost = 200;
    }
    EXPECT_THAT(segment.candidate(i), EqualsCandidate(expected_for_pos));
  }
}

// CalculatorRewriter should convert an expression which is separated to
// multiple conversion segments. This test verifies it.
TEST_F(CalculatorRewriterTest, SeparatedSegmentsTest) {
  CalculatorRewriter calculator_rewriter;

  {
    // Flag is false (default): Rewrite returns false,
    // CheckResizeSegmentsRequest returns resize request.
    Segments segments;
    AddSegment("1", "1", &segments);
    AddSegment("+", "+", &segments);
    AddSegment("1", "1", &segments);
    AddSegment("=", "=", &segments);

    const ConversionRequest convreq = ConvReq(config_, request_, "1+1=");
    ASSERT_FALSE(calculator_rewriter.Rewrite(convreq, &segments));

    std::optional<RewriterInterface::ResizeSegmentsRequest> resize_request =
        calculator_rewriter.CheckResizeSegmentsRequest(convreq, segments);
    ASSERT_TRUE(resize_request.has_value());
    EXPECT_EQ(resize_request->segment_index, 0);
    EXPECT_EQ(resize_request->segment_sizes[0], 4);
  }

  {
    // Flag is true: Rewrite returns true, CheckResizeSegmentsRequest returns
    // std::nullopt.
    Segments segments;
    AddSegment("1", "1", &segments);
    AddSegment("+", "+", &segments);
    AddSegment("1", "1", &segments);
    AddSegment("=", "=", &segments);

    commands::Request request_proto = request_;
    request_proto.mutable_decoder_experiment_params()
        ->set_enable_multi_segment_candidate(true);
    const ConversionRequest convreq = ConvReq(config_, request_proto, "1+1=");
    std::optional<RewriterInterface::ResizeSegmentsRequest> resize_request =
        calculator_rewriter.CheckResizeSegmentsRequest(convreq, segments);
    EXPECT_FALSE(resize_request.has_value());

    ASSERT_TRUE(calculator_rewriter.Rewrite(convreq, &segments));
    const int index = GetIndexOfCalculatedCandidate(segments);
    ASSERT_NE(-1, index);
    ASSERT_GT(segments.segment(0).candidates_size(), index + 2);
    EXPECT_EQ("2", segments.segment(0).candidate(index).value);
    EXPECT_EQ(4, segments.segment(0).candidate(index).converted_segment_count);
    EXPECT_EQ("1+1=2", segments.segment(0).candidate(index + 1).value);
    EXPECT_EQ(
        4, segments.segment(0).candidate(index + 1).converted_segment_count);
    EXPECT_EQ("1+1=", segments.segment(0).candidate(index + 2).value);
    EXPECT_EQ("", segments.segment(0).candidate(index + 2).description);
    EXPECT_EQ(
        4, segments.segment(0).candidate(index + 2).converted_segment_count);
  }

  {
    // Flag is true, but segments are already resized: Rewrite returns false.
    Segments segments;
    AddSegment("1", "1", &segments);
    AddSegment("+", "+", &segments);
    AddSegment("1", "1", &segments);
    AddSegment("=", "=", &segments);
    segments.set_resized(true);

    commands::Request request_proto = request_;
    request_proto.mutable_decoder_experiment_params()
        ->set_enable_multi_segment_candidate(true);
    const ConversionRequest convreq = ConvReq(config_, request_proto, "1+1=");
    EXPECT_FALSE(calculator_rewriter.Rewrite(convreq, &segments));
  }

  {
    // Flag is true, but segment 0 is FIXED_VALUE: Rewrite returns false.
    Segments segments;
    AddSegment("1", "1", &segments);
    AddSegment("+", "+", &segments);
    AddSegment("1", "1", &segments);
    AddSegment("=", "=", &segments);
    segments.mutable_conversion_segment(0)->set_segment_type(
        Segment::FIXED_VALUE);

    commands::Request request_proto = request_;
    request_proto.mutable_decoder_experiment_params()
        ->set_enable_multi_segment_candidate(true);
    const ConversionRequest convreq = ConvReq(config_, request_proto, "1+1=");
    EXPECT_FALSE(calculator_rewriter.Rewrite(convreq, &segments));
  }
}

// CalculatorRewriter should convert an expression starting with '='.
TEST_F(CalculatorRewriterTest, ExpressionStartingWithEqualTest) {
  CalculatorRewriter calculator_rewriter;
  const ConversionRequest request =
      ConversionRequestBuilder().SetKey("=1+1").Build();

  Segments segments;
  SetSegment("=1+1", "=1+1", &segments);
  calculator_rewriter.Rewrite(request, &segments);
  int index = GetIndexOfCalculatedCandidate(segments);
  EXPECT_NE(-1, index);
  EXPECT_EQ("2", segments.segment(0).candidate(index).value);
  EXPECT_TRUE(
      ContainsCalculatedResult(segments.segment(0).candidate(index + 1)));
  // CalculatorRewriter should append the result to the side '=' exists.
  EXPECT_EQ("2=1+1", segments.segment(0).candidate(index + 1).value);
}

// Verify the description of calculator candidate.
TEST_F(CalculatorRewriterTest, DescriptionCheckTest) {
  constexpr char kExpression[] = "５・（８／４）ー７％３＋６＾−１＊９＝";
  // Expected description
  const std::string description = kCalculationDescription;

  CalculatorRewriter calculator_rewriter;

  Segments segments;
  AddSegment(kExpression, kExpression, &segments);

  const ConversionRequest convreq = ConvReq(config_, request_, kExpression);
  calculator_rewriter.Rewrite(convreq, &segments);
  const int index = GetIndexOfCalculatedCandidate(segments);

  EXPECT_EQ(segments.segment(0).candidate(index).description, description);
  EXPECT_TRUE(
      ContainsCalculatedResult(segments.segment(0).candidate(index + 1)));
}

TEST_F(CalculatorRewriterTest, ConfigTest) {
  CalculatorRewriter calculator_rewriter;
  {
    Segments segments;
    AddSegment("1", "1", &segments);
    AddSegment("+", "+", &segments);
    AddSegment("1", "1", &segments);
    AddSegment("=", "=", &segments);
    config_.set_use_calculator(true);
    commands::Request request_proto = request_;
    request_proto.mutable_decoder_experiment_params()
        ->set_enable_multi_segment_candidate(true);
    const ConversionRequest convreq = ConvReq(config_, request_proto, "1+1=");
    EXPECT_TRUE(calculator_rewriter.Rewrite(convreq, &segments));
    const int index = GetIndexOfCalculatedCandidate(segments);
    EXPECT_NE(-1, index);
    EXPECT_EQ("2", segments.segment(0).candidate(index).value);
    EXPECT_EQ(4, segments.segment(0).candidate(index).converted_segment_count);
  }

  {
    Segments segments;
    AddSegment("1", "1", &segments);
    AddSegment("+", "+", &segments);
    AddSegment("1", "1", &segments);
    AddSegment("=", "=", &segments);
    config_.set_use_calculator(false);
    const ConversionRequest convreq = ConvReq(config_, request_, "1+1=");
    EXPECT_FALSE(calculator_rewriter.Rewrite(convreq, &segments));
    EXPECT_FALSE(
        calculator_rewriter.CheckResizeSegmentsRequest(convreq, segments)
            .has_value());
  }
}

TEST_F(CalculatorRewriterTest, MobileEnvironmentTest) {
  CalculatorRewriter rewriter;
  {
    request_.set_mixed_conversion(true);
    const ConversionRequest convreq = ConvReq(config_, request_);
    EXPECT_EQ(RewriterInterface::ALL, rewriter.capability(convreq));
  }
  {
    request_.set_mixed_conversion(false);
    const ConversionRequest convreq = ConvReq(config_, request_);
    EXPECT_EQ(RewriterInterface::CONVERSION, rewriter.capability(convreq));
  }
}

TEST_F(CalculatorRewriterTest, EmptyKeyTest) {
  CalculatorRewriter calculator_rewriter;
  {
    Segments segments;
    AddSegment("", "1", &segments);
    config_.set_use_calculator(true);
    const ConversionRequest convreq = ConvReq(config_, request_, "");
    EXPECT_FALSE(calculator_rewriter.Rewrite(convreq, &segments));
  }
}

}  // namespace mozc
