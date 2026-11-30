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

#include "rewriter/symbol_rewriter.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <tuple>

#include "absl/log/check.h"
#include "absl/strings/string_view.h"
#include "base/util.h"
#include "converter/candidate.h"
#include "converter/inner_segment.h"
#include "converter/segments.h"
#include "data_manager/testing/mock_data_manager.h"
#include "protocol/commands.pb.h"
#include "request/conversion_request.h"
#include "request/request_test_util.h"
#include "rewriter/rewriter_interface.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/test_peer.h"

namespace mozc {

class SymbolRewriterTestPeer : testing::TestPeer<SymbolRewriter> {
 public:
  explicit SymbolRewriterTestPeer(SymbolRewriter& rewriter)
      : testing::TestPeer<SymbolRewriter>(rewriter) {}

  PEER_METHOD(RewriteEachCandidate);
};

namespace {

void AddSegment(const absl::string_view key, const absl::string_view value,
                Segments* segments) {
  Segment* seg = segments->push_back_segment();
  seg->set_key(key);
  converter::Candidate* candidate = seg->add_candidate();
  candidate->value = std::string(value);
  candidate->content_key = std::string(key);
  candidate->content_value = std::string(value);
}

void AddCandidate(const absl::string_view value, Segment* segment) {
  converter::Candidate* candidate = segment->add_candidate();
  candidate->value = std::string(value);
  candidate->content_key = segment->key();
  candidate->content_value = std::string(value);
}

bool HasCandidateAndDescription(const Segments& segments, int index,
                                const absl::string_view key,
                                const absl::string_view description) {
  CHECK_GT(segments.segments_size(), index);
  bool check_description = !description.empty();

  for (size_t i = 0; i < segments.segment(index).candidates_size(); ++i) {
    const converter::Candidate& candidate =
        segments.segment(index).candidate(i);
    if (candidate.value == key) {
      if (check_description) {
        bool result = candidate.description == description;
        return result;
      } else {
        return true;
      }
    }
  }
  return false;
}

int GetCandidateIndex(const Segments& segments, int index,
                      const absl::string_view key) {
  for (size_t i = 0; i < segments.segment(index).candidates_size(); ++i) {
    const converter::Candidate& candidate =
        segments.segment(index).candidate(i);
    if (candidate.value == key) {
      return i;
    }
  }
  return -1;
}

bool HasCandidate(const Segments& segments, int index,
                  const absl::string_view value) {
  return HasCandidateAndDescription(segments, index, value, "");
}

}  // namespace

class SymbolRewriterTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    data_manager_ = std::make_unique<testing::MockDataManager>();
  }

  std::unique_ptr<testing::MockDataManager> data_manager_;
};

// Note that these tests are using default symbol dictionary.
// Test result can be changed if symbol dictionary is modified.
// TODO(toshiyuki): Modify symbol rewriter so that we can use symbol dictionary
// for testing.
TEST_F(SymbolRewriterTest, CheckResizeSegmentsRequestTest) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());

  {
    // Two segments should be resized to one segment (i.e. "ー>") (flag =
    // false).
    Segments segments;
    AddSegment("ー", "test", &segments);
    AddSegment(">", "test", &segments);
    const ConversionRequest request =
        ConversionRequestBuilder().SetKey("ー>").Build();
    std::optional<RewriterInterface::ResizeSegmentsRequest> resize_request =
        symbol_rewriter.CheckResizeSegmentsRequest(request, segments);
    ASSERT_TRUE(resize_request.has_value());
    EXPECT_EQ(resize_request->segment_index, 0);
    EXPECT_EQ(resize_request->segment_sizes[0], 2);
  }
  {
    // Two segments with flag = true (multi-segment candidate).
    Segments segments;
    AddSegment("ー", "test", &segments);
    AddSegment(">", "test", &segments);
    commands::Request request_proto;
    request_proto.mutable_decoder_experiment_params()
        ->set_enable_multi_segment_candidate(true);
    const ConversionRequest request = ConversionRequestBuilder()
                                          .SetRequest(request_proto)
                                          .SetKey("ー>")
                                          .Build();
    std::optional<RewriterInterface::ResizeSegmentsRequest> resize_request =
        symbol_rewriter.CheckResizeSegmentsRequest(request, segments);
    EXPECT_FALSE(resize_request.has_value());
    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_TRUE(HasCandidate(segments, 0, "→"));
    const Segment& seg = segments.conversion_segment(0);
    bool found = false;
    for (size_t i = 0; i < seg.candidates_size(); ++i) {
      if (seg.candidate(i).value == "→") {
        EXPECT_EQ(seg.candidate(i).converted_segment_count, 2);
        found = true;
        break;
      }
    }
    EXPECT_TRUE(found);
  }
  {
    // Already resized.
    Segments segments;
    AddSegment("ー", "test", &segments);
    AddSegment(">", "test", &segments);
    segments.set_resized(true);
    const ConversionRequest request =
        ConversionRequestBuilder().SetKey("ー>").Build();
    std::optional<RewriterInterface::ResizeSegmentsRequest> resize_request =
        symbol_rewriter.CheckResizeSegmentsRequest(request, segments);
    EXPECT_FALSE(resize_request.has_value());

    commands::Request multi_request_proto;
    multi_request_proto.mutable_decoder_experiment_params()
        ->set_enable_multi_segment_candidate(true);
    const ConversionRequest multi_request = ConversionRequestBuilder()
                                                .SetRequest(multi_request_proto)
                                                .SetKey("ー>")
                                                .Build();
    EXPECT_TRUE(symbol_rewriter.Rewrite(multi_request, &segments));
    EXPECT_FALSE(HasCandidate(segments, 0, "→"));
  }
  {
    // Segment 0 is FIXED_VALUE (flag = true): must not insert multi-segment
    // candidate.
    Segments segments;
    AddSegment("ー", "test", &segments);
    AddSegment(">", "test", &segments);
    segments.mutable_conversion_segment(0)->set_segment_type(
        Segment::FIXED_VALUE);
    commands::Request request_proto;
    request_proto.mutable_decoder_experiment_params()
        ->set_enable_multi_segment_candidate(true);
    const ConversionRequest request = ConversionRequestBuilder()
                                          .SetRequest(request_proto)
                                          .SetKey("ー>")
                                          .Build();
    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_FALSE(HasCandidate(segments, 0, "→"));
  }
  {
    // Single segment.
    Segments segments;
    AddSegment("ー>", "test", &segments);
    const ConversionRequest request =
        ConversionRequestBuilder().SetKey("ー>").Build();
    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_TRUE(HasCandidate(segments, 0, "→"));
  }
  {
    // No applicable symbols.
    Segments segments;
    AddSegment("ー", "test", &segments);
    AddSegment("ー", "test", &segments);
    const ConversionRequest request =
        ConversionRequestBuilder().SetKey("ーー").Build();
    std::optional<RewriterInterface::ResizeSegmentsRequest> resize_request =
        symbol_rewriter.CheckResizeSegmentsRequest(request, segments);
    EXPECT_FALSE(resize_request.has_value());
  }
}

TEST_F(SymbolRewriterTest, TriggerRewriteEachTest) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());
  SymbolRewriterTestPeer symbol_rewriter_peer(symbol_rewriter);

  const ConversionRequest request;
  {
    Segments segments;
    AddSegment("ー", "test", &segments);
    AddSegment(">", "test", &segments);
    EXPECT_TRUE(symbol_rewriter_peer.RewriteEachCandidate(request, &segments));
    EXPECT_EQ(segments.segments_size(), 2);
    EXPECT_TRUE(HasCandidate(segments, 0, "―"));
    EXPECT_FALSE(HasCandidate(segments, 0, "→"));
    EXPECT_TRUE(HasCandidate(segments, 1, "〉"));
  }
}

TEST_F(SymbolRewriterTest, RareSymbolTest) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());
  const ConversionRequest request;
  constexpr int kCandidatesSize = 100;
  {
    Segments segments;
    AddSegment("あ", {"あ"}, &segments);
    for (int i = 0; i < kCandidatesSize; ++i) {
      AddCandidate("test", segments.mutable_segment(0));
    }
    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_TRUE(
        HasCandidateAndDescription(segments, 0, "\U0001B002", "安の変体仮名"));
    EXPECT_TRUE(
        HasCandidateAndDescription(segments, 0, "\U0001B003", "愛の変体仮名"));
    EXPECT_FALSE(
        HasCandidateAndDescription(segments, 0, "\U0001B007", "伊の変体仮名"));

    // Kana variants are put at bottom.
    EXPECT_GT(GetCandidateIndex(segments, 0, "\U0001B002"), kCandidatesSize);
    EXPECT_GT(GetCandidateIndex(segments, 0, "\U0001B003"), kCandidatesSize);
  }
  {
    Segments segments;
    AddSegment("いぇ", {"いぇ"}, &segments);
    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_TRUE(
        HasCandidateAndDescription(segments, 0, "\U0001B001", "江の変体仮名"));
    EXPECT_TRUE(
        HasCandidateAndDescription(segments, 0, "\U0001B121", "変体仮名"));
  }

  {
    Segments segments;
    AddSegment("いぬ", {"いぬ"}, &segments);
    for (int i = 0; i < kCandidatesSize; ++i) {
      AddCandidate("test", segments.mutable_segment(0));
    }
    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_GT(GetCandidateIndex(segments, 0, "\U000130E1"), kCandidatesSize);
  }
}

TEST_F(SymbolRewriterTest, TriggerRewriteDescriptionTest) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());
  SymbolRewriterTestPeer symbol_rewriter_peer(symbol_rewriter);
  const ConversionRequest request;
  {
    Segments segments;
    AddSegment("したつき", "test", &segments);
    EXPECT_TRUE(symbol_rewriter_peer.RewriteEachCandidate(request, &segments));
    EXPECT_EQ(segments.segments_size(), 1);
    EXPECT_TRUE(
        HasCandidateAndDescription(segments, 0, "₍", "下付き文字(始め丸括弧)"));
  }
}

TEST_F(SymbolRewriterTest, InsertAfterSingleKanjiAndT13n) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());
  const ConversionRequest request;
  {
    Segments segments;
    AddSegment("てん", "てん", &segments);
    Segment* seg = segments.mutable_segment(0);
    // Add 15 single-kanji and transliterated candidates
    AddCandidate("点", seg);
    AddCandidate("転", seg);
    AddCandidate("天", seg);
    AddCandidate("てん", seg);
    AddCandidate("テン", seg);
    AddCandidate("展", seg);
    AddCandidate("店", seg);
    AddCandidate("典", seg);
    AddCandidate("添", seg);
    AddCandidate("填", seg);
    AddCandidate("顛", seg);
    AddCandidate("辿", seg);
    AddCandidate("纏", seg);
    AddCandidate("甜", seg);
    AddCandidate("貼", seg);

    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_GT(segments.segment(0).candidates_size(), 16);
    for (int i = 0; i < 16; ++i) {
      absl::string_view value = segments.segment(0).candidate(i).value;
      EXPECT_FALSE(Util::IsScriptType(value, Util::UNKNOWN_SCRIPT))
          << i << ": " << value;
    }
  }
}

TEST_F(SymbolRewriterTest, InsertSymbolsPositionMobileSymbolKey) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());

  commands::Request command_request;
  request_test_util::FillMobileRequest(&command_request);
  const ConversionRequest request =
      ConversionRequestBuilder().SetRequest(command_request).Build();

  {
    Segments segments;
    AddSegment("%", "%", &segments);  // segments from symbol key.
    Segment* seg = segments.mutable_segment(0);
    // Add predictive candidates.
    AddCandidate("%引き", seg);
    AddCandidate("%増し", seg);
    AddCandidate("%台", seg);
    AddCandidate("%超え", seg);

    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_GT(segments.segment(0).candidates_size(), 5);
    // Full width should be inserted with high ranking.
    EXPECT_EQ(segments.segment(0).candidate(1).value, "％");
  }
}

TEST_F(SymbolRewriterTest, InsertSymbolsPositionMobileAlphabetKey) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());

  commands::Request command_request;
  request_test_util::FillMobileRequest(&command_request);
  const ConversionRequest request =
      ConversionRequestBuilder().SetRequest(command_request).Build();

  {
    Segments segments;
    AddSegment("a", "app", &segments);  // segments from alphabet key.
    Segment* seg = segments.mutable_segment(0);
    // Add predictive candidates.
    AddCandidate("apple", seg);
    AddCandidate("align", seg);
    AddCandidate("andy", seg);
    AddCandidate("at", seg);

    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_GT(segments.segment(0).candidates_size(), 5);  // Symbols were added
    // Should keep top candidates.
    EXPECT_EQ(segments.segment(0).candidate(0).value, "app");
    EXPECT_EQ(segments.segment(0).candidate(1).value, "apple");
    EXPECT_EQ(segments.segment(0).candidate(2).value, "align");
  }
}

TEST_F(SymbolRewriterTest, SetKey) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());

  Segments segments;
  const ConversionRequest request;

  Segment* segment = segments.push_back_segment();
  const std::string kKey = "てん";
  segment->set_key(kKey);
  converter::Candidate* candidate = segment->add_candidate();
  candidate->key = "strange key";
  candidate->value = "strange value";
  candidate->content_key = "strange key";
  candidate->content_value = "strange value";
  EXPECT_EQ(segment->candidates_size(), 1);
  EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
  EXPECT_GT(segment->candidates_size(), 1);
  for (size_t i = 1; i < segment->candidates_size(); ++i) {
    EXPECT_EQ(segment->candidate(i).key, kKey);
  }
}

TEST_F(SymbolRewriterTest, MobileEnvironmentTest) {
  commands::Request request;
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());

  {
    request.set_mixed_conversion(true);
    const ConversionRequest convreq =
        ConversionRequestBuilder().SetRequest(request).Build();
    EXPECT_EQ(symbol_rewriter.capability(convreq), RewriterInterface::ALL);
  }

  {
    request.set_mixed_conversion(false);
    const ConversionRequest convreq =
        ConversionRequestBuilder().SetRequest(request).Build();
    EXPECT_EQ(symbol_rewriter.capability(convreq),
              RewriterInterface::CONVERSION);
  }
}

TEST_F(SymbolRewriterTest, ExpandSpace) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());

  Segments segments;
  const ConversionRequest request;

  Segment* segment = segments.push_back_segment();
  segment->set_key(" ");
  converter::Candidate* candidate = segment->add_candidate();
  candidate->key = " ";
  candidate->value = " ";
  candidate->content_key = " ";
  candidate->content_value = " ";
  candidate->inner_segment_boundary = converter::BuildInnerSegmentBoundary(
      {{1, 1, 1, 1}}, candidate->key, candidate->value);

  EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
  EXPECT_LE(2, segment->candidates_size());

  const converter::Candidate& cand0 = segment->candidate(0);
  EXPECT_EQ(cand0.key, " ");
  EXPECT_EQ(cand0.value, " ");
  EXPECT_EQ(cand0.content_key, " ");
  EXPECT_EQ(cand0.content_value, " ");
  ASSERT_EQ(cand0.inner_segment_boundary.size(), 1);

  const char* kFullWidthSpace = "　";
  const converter::Candidate& cand1 = segment->candidate(1);
  EXPECT_EQ(cand1.key, " ");
  EXPECT_EQ(cand1.value, kFullWidthSpace);
  EXPECT_EQ(cand1.content_key, " ");
  EXPECT_EQ(cand1.content_value, kFullWidthSpace);
  EXPECT_TRUE(cand1.inner_segment_boundary.empty());
}

TEST_F(SymbolRewriterTest, InvalidSizeOfSegments) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());

  // Valid case: segment size is 1.
  {
    Segments segments;
    const ConversionRequest request;

    // 1 segment. There are symbols assigned to "ぎりしゃ".
    AddSegment("ぎりしゃ", "test", &segments);
    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
  }

  // Invalid case: segment size is not 1.
  {
    Segments segments;
    const ConversionRequest request;

    // 0 segments.
    EXPECT_FALSE(symbol_rewriter.Rewrite(request, &segments));

    // 2 segments. When enable_multi_segment_candidate is false,
    // segments are evaluated individually and request.key() ("おんがく")
    // is not used. Since neither "おん" nor "がく" is a symbol on its own,
    // Rewrite() returns false.
    AddSegment("おん", "test", &segments);
    AddSegment("がく", "test", &segments);
    EXPECT_FALSE(symbol_rewriter.Rewrite(request, &segments));
  }
}

TEST_F(SymbolRewriterTest, CaseNormalizationTest) {
  auto symbol_rewriter = std::make_from_tuple<SymbolRewriter>(
      data_manager_->GetSymbolRewriterData());
  const ConversionRequest request;

  // "tm" (half-width lower) is not defined in symbol.tsv, but it should be
  // automatically generated and registered by
  // gen_symbol_rewriter_dictionary_main.
  {
    Segments segments;
    AddSegment("tm", "tm", &segments);
    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_TRUE(HasCandidate(segments, 0, "™"));
  }

  // "ＴＭ" (full-width upper) should also be automatically registered.
  {
    Segments segments;
    AddSegment("ＴＭ", "ＴＭ", &segments);
    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_TRUE(HasCandidate(segments, 0, "™"));
  }

  // "ｔｍ" (full-width lower) should also be automatically registered.
  {
    Segments segments;
    AddSegment("ｔｍ", "ｔｍ", &segments);
    EXPECT_TRUE(symbol_rewriter.Rewrite(request, &segments));
    EXPECT_TRUE(HasCandidate(segments, 0, "™"));
  }
}

}  // namespace mozc
