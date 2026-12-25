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

#ifndef NO_USAGE_REWRITER
#include "rewriter/usage_rewriter.h"

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>

#include "absl/strings/string_view.h"
#include "base/bits.h"
#include "base/container/serialized_string_array.h"
#include "base/container/tuple.h"
#include "config/config_handler.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "data_manager/testing/test_data_manager.h"
#include "dictionary/pos_matcher.h"
#include "dictionary/user_dictionary.h"
#include "dictionary/user_pos.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/test_peer.h"

namespace mozc {
namespace {

using dictionary::UserDictionary;
using dictionary::UserPos;

void AddCandidate(const absl::string_view key, const absl::string_view value,
                  const absl::string_view content_key,
                  const absl::string_view content_value, Segment* segment) {
  converter::Candidate* candidate = segment->add_candidate();
  candidate->key = std::string(key);
  candidate->value = std::string(value);
  candidate->content_key = std::string(content_key);
  candidate->content_value = std::string(content_value);
}

}  // namespace

class UsageRewriterTestPeer : public testing::TestPeer<UsageRewriter> {
 public:
  explicit UsageRewriterTestPeer(UsageRewriter& rewriter)
      : testing::TestPeer<UsageRewriter>(rewriter) {}

  PEER_STATIC_METHOD(GetKanjiPrefixAndOneHiragana);
  PEER_VARIABLE(string_array_);
};

class UsageRewriterTest : public testing::TestWithTempUserProfile {
 protected:
  UsageRewriterTest()
      : pos_matcher_(data_manager_.GetPosMatcherData()),
        user_dictionary_(make_unique_from_tuples<dictionary::UserPos>(
                             data_manager_.GetUserPosData()),
                         pos_matcher_) {}

  void SetUp() override { config::ConfigHandler::GetDefaultConfig(&config_); }

  void TearDown() override {
    // just in case, reset the config
    config::ConfigHandler::GetDefaultConfig(&config_);
  }

  std::unique_ptr<UsageRewriter> CreateUsageRewriter() const {
    return make_unique_from_tuples<UsageRewriter>(
        data_manager_.GetUsageRewriterData(), user_dictionary_, pos_matcher_);
  }

  static ConversionRequest ConvReq(const config::Config& config,
                                   const commands::Request& request) {
    return ConversionRequestBuilder()
        .SetConfig(config)
        .SetRequest(request)
        .Build();
  }

 private:
  const testing::TestDataManager data_manager_;

 protected:
  commands::Request request_;
  config::Config config_;

  dictionary::PosMatcher pos_matcher_;
  UserDictionary user_dictionary_;
};

TEST_F(UsageRewriterTest, CapabilityTest) {
  std::unique_ptr<UsageRewriter> rewriter(CreateUsageRewriter());
  const ConversionRequest convreq = ConvReq(config_, request_);
  EXPECT_EQ(rewriter->capability(convreq),
            RewriterInterface::CONVERSION | RewriterInterface::PREDICTION);
}

TEST_F(UsageRewriterTest, ConjugationTest) {
  Segments segments;
  std::unique_ptr<UsageRewriter> rewriter(CreateUsageRewriter());
  Segment* seg;

  segments.Clear();
  seg = segments.push_back_segment();
  seg->set_key("うたえば");
  AddCandidate("うたえば", "歌えば", "うたえ", "歌え", seg);
  AddCandidate("うたえば", "唱えば", "うたえ", "唄え", seg);
  const ConversionRequest convreq = ConvReq(config_, request_);
  EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_title, "歌う");
  EXPECT_NE(segments.conversion_segment(0).candidate(0).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).usage_title, "唄う");
  EXPECT_NE(segments.conversion_segment(0).candidate(1).usage_description, "");
}

TEST_F(UsageRewriterTest, SingleSegmentSingleCandidateTest) {
  Segments segments;
  std::unique_ptr<UsageRewriter> rewriter(CreateUsageRewriter());
  Segment* seg;
  const ConversionRequest convreq = ConvReq(config_, request_);

  segments.Clear();
  seg = segments.push_back_segment();
  seg->set_key("あおい");
  AddCandidate("あおい", "青い", "あおい", "青い", seg);
  EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_title, "青い");
  EXPECT_NE(segments.conversion_segment(0).candidate(0).usage_description, "");

  segments.Clear();
  seg = segments.push_back_segment();
  seg->set_key("あおい");
  AddCandidate("あおい", "あああ", "あおい", "あああ", seg);
  EXPECT_FALSE(rewriter->Rewrite(convreq, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_title, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_description, "");
}

TEST_F(UsageRewriterTest, ConfigTest) {
  Segments segments;
  std::unique_ptr<UsageRewriter> rewriter(CreateUsageRewriter());
  Segment* seg;

  // Default setting
  {
    segments.Clear();
    seg = segments.push_back_segment();
    seg->set_key("あおい");
    AddCandidate("あおい", "青い", "あおい", "青い", seg);
    const ConversionRequest convreq = ConvReq(config_, request_);
    EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
  }

  {
    config_.mutable_information_list_config()->set_use_local_usage_dictionary(
        false);

    segments.Clear();
    seg = segments.push_back_segment();
    seg->set_key("あおい");
    AddCandidate("あおい", "青い", "あおい", "青い", seg);
    const ConversionRequest convreq = ConvReq(config_, request_);
    EXPECT_FALSE(rewriter->Rewrite(convreq, &segments));
  }

  {
    config_.mutable_information_list_config()->set_use_local_usage_dictionary(
        true);

    segments.Clear();
    seg = segments.push_back_segment();
    seg->set_key("あおい");
    AddCandidate("あおい", "青い", "あおい", "青い", seg);
    const ConversionRequest convreq = ConvReq(config_, request_);
    EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
  }
}

TEST_F(UsageRewriterTest, SingleSegmentMultiCandidatesTest) {
  Segments segments;
  std::unique_ptr<UsageRewriter> rewriter(CreateUsageRewriter());
  Segment* seg;
  const ConversionRequest convreq = ConvReq(config_, request_);

  segments.Clear();
  seg = segments.push_back_segment();
  seg->set_key("あおい");
  AddCandidate("あおい", "青い", "あおい", "青い", seg);
  AddCandidate("あおい", "蒼い", "あおい", "蒼い", seg);
  EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_title, "青い");
  EXPECT_NE(segments.conversion_segment(0).candidate(0).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).usage_title, "蒼い");
  EXPECT_NE(segments.conversion_segment(0).candidate(1).usage_description, "");

  segments.Clear();
  seg = segments.push_back_segment();
  seg->set_key("あおい");
  AddCandidate("あおい", "青い", "あおい", "青い", seg);
  AddCandidate("あおい", "あああ", "あおい", "あああ", seg);
  EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_title, "青い");
  EXPECT_NE(segments.conversion_segment(0).candidate(0).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).usage_title, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).usage_description, "");

  segments.Clear();
  seg = segments.push_back_segment();
  seg->set_key("あおい");
  AddCandidate("あおい", "あああ", "あおい", "あああ", seg);
  AddCandidate("あおい", "青い", "あおい", "青い", seg);
  EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_title, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).usage_title, "青い");
  EXPECT_NE(segments.conversion_segment(0).candidate(1).usage_description, "");

  segments.Clear();
  seg = segments.push_back_segment();
  seg->set_key("あおい");
  AddCandidate("あおい", "あああ", "あおい", "あああ", seg);
  AddCandidate("あおい", "いいい", "あおい", "いいい", seg);
  EXPECT_FALSE(rewriter->Rewrite(convreq, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_title, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).usage_title, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).usage_description, "");
}

TEST_F(UsageRewriterTest, MultiSegmentsTest) {
  Segments segments;
  std::unique_ptr<UsageRewriter> rewriter(CreateUsageRewriter());
  Segment* seg;
  const ConversionRequest convreq = ConvReq(config_, request_);

  segments.Clear();
  seg = segments.push_back_segment();
  seg->set_key("あおく");
  AddCandidate("あおく", "青く", "あおく", "青く", seg);
  AddCandidate("あおく", "蒼く", "あおく", "蒼く", seg);
  AddCandidate("あおく", "アオク", "あおく", "アオク", seg);
  seg = segments.push_back_segment();
  seg->set_key("うたえば");
  AddCandidate("うたえば", "歌えば", "うたえ", "歌え", seg);
  AddCandidate("うたえば", "唱えば", "うたえ", "唄え", seg);
  EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_title, "青い");
  EXPECT_NE(segments.conversion_segment(0).candidate(0).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).usage_title, "蒼い");
  EXPECT_NE(segments.conversion_segment(0).candidate(1).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(2).usage_title, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(2).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(1).candidate(0).usage_title, "歌う");
  EXPECT_NE(segments.conversion_segment(1).candidate(0).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(1).candidate(1).usage_title, "唄う");
  EXPECT_NE(segments.conversion_segment(1).candidate(1).usage_description, "");
}

TEST_F(UsageRewriterTest, SameUsageTest) {
  Segments segments;
  std::unique_ptr<UsageRewriter> rewriter(CreateUsageRewriter());
  Segment* seg;
  const ConversionRequest convreq = ConvReq(config_, request_);

  seg = segments.push_back_segment();
  seg->set_key("うたえば");
  AddCandidate("うたえば", "歌えば", "うたえ", "歌え", seg);
  AddCandidate("うたえば", "唱えば", "うたえ", "唄え", seg);
  AddCandidate("うたえば", "唱エバ", "うたえ", "唄え", seg);
  EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_title, "歌う");
  EXPECT_NE(segments.conversion_segment(0).candidate(0).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).usage_title, "唄う");
  EXPECT_NE(segments.conversion_segment(0).candidate(1).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(0).candidate(2).usage_title, "唄う");
  EXPECT_NE(segments.conversion_segment(0).candidate(2).usage_description, "");
  EXPECT_NE(segments.conversion_segment(0).candidate(0).usage_id,
            segments.conversion_segment(0).candidate(1).usage_id);
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).usage_id,
            segments.conversion_segment(0).candidate(2).usage_id);
}

TEST_F(UsageRewriterTest, GetKanjiPrefixAndOneHiragana) {
  EXPECT_EQ(UsageRewriterTestPeer::GetKanjiPrefixAndOneHiragana("合わせる"),
            "合わ");
  EXPECT_EQ(UsageRewriterTestPeer::GetKanjiPrefixAndOneHiragana("合う"),
            "合う");
  EXPECT_EQ(UsageRewriterTestPeer::GetKanjiPrefixAndOneHiragana("合合わせる"),
            "合合わ");
  EXPECT_EQ(UsageRewriterTestPeer::GetKanjiPrefixAndOneHiragana("合"), "");
  EXPECT_EQ(UsageRewriterTestPeer::GetKanjiPrefixAndOneHiragana("京都"), "");
  EXPECT_EQ(UsageRewriterTestPeer::GetKanjiPrefixAndOneHiragana("合合合わせる"),
            "");
  EXPECT_EQ(UsageRewriterTestPeer::GetKanjiPrefixAndOneHiragana("カタカナ"),
            "");
  EXPECT_EQ(UsageRewriterTestPeer::GetKanjiPrefixAndOneHiragana("abc"), "");
  EXPECT_EQ(UsageRewriterTestPeer::GetKanjiPrefixAndOneHiragana("あ合わせる"),
            "");
}

TEST_F(UsageRewriterTest, CommentFromUserDictionary) {
  // Load mock data
  {
    user_dictionary::UserDictionaryStorage storage;
    user_dictionary::UserDictionary* dic = storage.add_dictionaries();

    user_dictionary::UserDictionary::Entry* entry = dic->add_entries();
    entry->set_key("うま");
    entry->set_value("アルパカ");
    entry->set_pos(user_dictionary::UserDictionary::NOUN);
    entry->set_comment("アルパカコメント");

    user_dictionary_.Load(storage);
  }

  // Emulates the conversion of key="うま".
  Segments segments;
  segments.Clear();
  Segment* seg = segments.push_back_segment();
  seg->set_key("うま");
  AddCandidate("うま", "Horse", "うま", "Horse", seg);
  AddCandidate("うま", "アルパカ", "うま", "アルパカ", seg);

  std::unique_ptr<UsageRewriter> rewriter(CreateUsageRewriter());
  const ConversionRequest convreq = ConvReq(config_, request_);
  EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));

  // Result of ("うま", "Horse"). No comment is expected.
  const converter::Candidate& cand0 =
      segments.conversion_segment(0).candidate(0);
  EXPECT_TRUE(cand0.usage_title.empty());
  EXPECT_TRUE(cand0.usage_description.empty());

  // Result of ("うま", "アルパカ"). Comment from user dictionary is expected.
  const converter::Candidate& cand1 =
      segments.conversion_segment(0).candidate(1);
  EXPECT_EQ(cand1.usage_title, "アルパカ");
  EXPECT_EQ(cand1.usage_description, "アルパカコメント");
}

TEST_F(UsageRewriterTest, MalformedUsageDataIsIgnoredSafely) {
  std::unique_ptr<uint32_t[]> str_buf;
  const absl::string_view string_array =
      SerializedStringArray::SerializeToBuffer(
          {"よみ", "表記", "意味", "", "除外1", "除外2", "接尾", "有効2"},
          &str_buf);

  auto pack_u32 = [](std::initializer_list<uint32_t> vals) {
    std::string out(vals.size() * sizeof(uint32_t), '\0');
    auto it = out.begin();
    for (const uint32_t v : vals) {
      it = StoreUnalignedLittle<uint32_t>(v, it);
    }
    return out;
  };

  // conj_index is 22 bytes -> num_conj_indices == 5 ({1, 2, 3, 0, 1}),
  // conj_suffix is 20 bytes -> num_conj_suffix == 2:
  //   id 0 -> [1, 2) (valid; exact suffix_end == num_conj_suffix)
  //   id 1 -> [2, 3) (rejected; suffix_end == num_conj_suffix + 1)
  //   id 2 -> [3, 0) (rejected; suffix_begin > suffix_end)
  //   id 3 -> [0, 1) (valid; exact id + 1 == num_conj_indices - 1)
  //   id 4 -> [1, 2) in backing (rejected; exact id + 1 == num_conj_indices)
  const std::string conj_index_backing = pack_u32({1, 2, 3, 0, 1, 2});
  const absl::string_view conj_index =
      absl::string_view(conj_index_backing).substr(0, 22);
  const std::string conj_suffix_backing = pack_u32({99, 99, 3, 3, 3, 3});
  const absl::string_view conj_suffix =
      absl::string_view(conj_suffix_backing).substr(0, 20);
  const std::string base_suffix_backing = pack_u32({6, 0, 0, 0, 0, 0, 6, 0});
  const absl::string_view base_suffix =
      absl::string_view(base_suffix_backing).substr(0, 4);
  const std::string items = pack_u32({
      1, 5, 5, 4, 2,   // OOB conjugation_id = 4 (4 + 1 == num_conj_indices)
      2, 0, 1, 0, 99,  // Valid conjugation_id = 0, OOB meaning_index = 99
      3, 4, 4, 1, 2,   // OOB suffix_end = 3 > num_conj_suffix = 2
      4, 2, 2, 2, 2,   // Inverted suffix_begin = 3 > suffix_end = 0
      5, 7, 7, 3, 2,   // Valid conjugation_id = 3 (3 + 1 == num_conj_indices-1)
  });

  UsageRewriter rewriter(base_suffix, conj_suffix, conj_index, items,
                         string_array, user_dictionary_, pos_matcher_);

  Segments segments;
  Segment* seg0 = segments.push_back_segment();
  seg0->set_key("よみ");
  AddCandidate("よみ", "表記", "よみ", "表記", seg0);

  Segment* seg_valid2 = segments.push_back_segment();
  seg_valid2->set_key("有効2");
  AddCandidate("有効2", "有効2", "有効2", "有効2", seg_valid2);

  constexpr absl::string_view kIgnoredWords[] = {"除外1", "意味", "除外2"};
  for (const absl::string_view word : kIgnoredWords) {
    Segment* seg = segments.push_back_segment();
    seg->set_key(word);
    AddCandidate(word, word, word, word, seg);
  }

  const ConversionRequest convreq = ConvReq(config_, request_);
  EXPECT_TRUE(rewriter.Rewrite(convreq, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_title,
            "表記接尾");
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).usage_description, "");
  EXPECT_EQ(segments.conversion_segment(1).candidate(0).usage_title, "有効2");
  EXPECT_EQ(segments.conversion_segment(1).candidate(0).usage_description,
            "意味");
  for (int i = 2; i <= 4; ++i) {
    EXPECT_EQ(segments.conversion_segment(i).candidate(0).usage_title, "");
    EXPECT_EQ(segments.conversion_segment(i).candidate(0).usage_description,
              "");
  }
}

}  // namespace mozc

#endif  // NO_USAGE_REWRITER
