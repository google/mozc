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

#include "prediction/predictor.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "composer/composer.h"
#include "composer/table.h"
#include "config/config_handler.h"
#include "converter/attribute.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/dictionary_mock.h"
#include "engine/modules.h"
#include "prediction/predictor_interface.h"
#include "prediction/result.h"
#include "prediction/user_history_predictor.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "request/request_test_util.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/test_peer.h"

namespace mozc::prediction {
namespace {

using ::mozc::dictionary::MockDictionary;
using ::testing::_;
using ::testing::AtMost;
using ::testing::Return;
using ::testing::Unused;

class CheckCandSizeDictionaryPredictor : public PredictorInterface {
 public:
  explicit CheckCandSizeDictionaryPredictor(int expected_cand_size)
      : expected_cand_size_(expected_cand_size),
        predictor_name_("CheckCandSizeDictionaryPredictor") {}

  std::vector<Result> Predict(const ConversionRequest& request) const override {
    EXPECT_EQ(request.options().max_dictionary_prediction_candidates_size,
              expected_cand_size_);
    return std::vector<Result>(1);
  }

  absl::string_view GetPredictorName() const override {
    return predictor_name_;
  }

 private:
  const int expected_cand_size_;
  const std::string predictor_name_;
};

class CheckCandSizeUserHistoryPredictor : public PredictorInterface {
 public:
  CheckCandSizeUserHistoryPredictor(int expected_cand_size,
                                    int expected_cand_size_for_zero_query)
      : expected_cand_size_(expected_cand_size),
        expected_cand_size_for_zero_query_(expected_cand_size_for_zero_query),
        predictor_name_("CheckCandSizeUserHistoryPredictor") {}

  std::vector<Result> Predict(const ConversionRequest& request) const override {
    EXPECT_EQ(request.options().max_user_history_prediction_candidates_size,
              expected_cand_size_);
    EXPECT_EQ(request.options()
                  .max_user_history_prediction_candidates_size_for_zero_query,
              expected_cand_size_for_zero_query_);
    return std::vector<Result>(1);
  }

  absl::string_view GetPredictorName() const override {
    return predictor_name_;
  }

 private:
  const int expected_cand_size_;
  const int expected_cand_size_for_zero_query_;
  const std::string predictor_name_;
};

class NullPredictor : public PredictorInterface {
 public:
  explicit NullPredictor(bool ret)
      : return_value_(ret),
        predict_called_(false),
        predictor_name_("NullPredictor") {}

  std::vector<Result> Predict(const ConversionRequest& request) const override {
    predict_called_ = true;
    std::vector<Result> results(return_value_ ? 1 : 0);
    return results;
  }

  bool predict_called() const { return predict_called_; }

  void Clear() { predict_called_ = false; }

  absl::string_view GetPredictorName() const override {
    return predictor_name_;
  }

 private:
  bool return_value_;
  mutable bool predict_called_;
  const std::string predictor_name_;
};

class MockPredictor : public PredictorInterface {
 public:
  MockPredictor() = default;
  ~MockPredictor() override = default;
  MOCK_METHOD(std::vector<Result>, Predict, (const ConversionRequest& request),
              (const, override));
  MOCK_METHOD(std::vector<Result>, Convert, (const ConversionRequest& request),
              (const, override));
  MOCK_METHOD(absl::string_view, GetPredictorName, (), (const, override));
};

}  // namespace

class PredictorTestPeer : public testing::TestPeer<Predictor> {
 public:
  explicit PredictorTestPeer(Predictor& predictor)
      : testing::TestPeer<Predictor>(predictor) {}
  PEER_METHOD(MixCandidates);
  PEER_STATIC_METHOD(DemoteWeakUserHistory);
};

class MixedDecodingPredictorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    config_ = std::make_unique<config::Config>();
    config::ConfigHandler::GetDefaultConfig(config_.get());

    request_ = std::make_unique<commands::Request>();
    request_test_util::FillMobileRequest(request_.get());
    composer_ = std::make_unique<composer::Composer>(
        composer::Table::GetSharedDefaultTable(), *request_, *config_);

    auto modules = engine::ModulesPresetBuilder()
                       .PresetDictionary(std::make_unique<MockDictionary>())
                       .Build(std::make_unique<testing::MockDataManager>());
    CHECK_OK(modules);
    modules_ = std::move(modules.value());
  }

  ConversionRequest CreateConversionRequest(
      ConversionRequest::RequestType request_type) const {
    ConversionRequest::Options options = {.request_type = request_type};
    return ConversionRequestBuilder()
        .SetComposer(*composer_)
        .SetRequestView(*request_)
        .SetContextView(context_)
        .SetConfigView(*config_)
        .SetOptions(std::move(options))
        .Build();
  }

  std::unique_ptr<mozc::composer::Composer> composer_;
  std::unique_ptr<commands::Request> request_;
  std::unique_ptr<config::Config> config_;
  std::unique_ptr<engine::Modules> modules_;
  Result history_result_;
  commands::Context context_;
};

TEST_F(MixedDecodingPredictorTest, CallPredictorsForMobileSuggestion) {
  auto predictor = std::make_unique<Predictor>(
      *modules_, std::make_unique<CheckCandSizeDictionaryPredictor>(200),
      std::make_unique<CheckCandSizeUserHistoryPredictor>(3, 4));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
  EXPECT_FALSE(predictor->Predict(convreq).empty());
}

TEST_F(MixedDecodingPredictorTest, CallPredictorsForMobilePartialSuggestion) {
  auto predictor = std::make_unique<Predictor>(
      *modules_, std::make_unique<CheckCandSizeDictionaryPredictor>(200),
      // We don't call history predictor
      std::make_unique<CheckCandSizeUserHistoryPredictor>(-1, -1));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::PARTIAL_SUGGESTION);
  EXPECT_FALSE(predictor->Predict(convreq).empty());
}

TEST_F(MixedDecodingPredictorTest, CallPredictorsForMobilePrediction) {
  auto predictor = std::make_unique<Predictor>(
      *modules_, std::make_unique<CheckCandSizeDictionaryPredictor>(200),
      std::make_unique<CheckCandSizeUserHistoryPredictor>(3, 4));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::PREDICTION);
  EXPECT_FALSE(predictor->Predict(convreq).empty());
}

TEST_F(MixedDecodingPredictorTest, CallPredictorsForMobilePartialPrediction) {
  auto predictor = std::make_unique<Predictor>(
      *modules_, std::make_unique<CheckCandSizeDictionaryPredictor>(200),
      std::make_unique<CheckCandSizeUserHistoryPredictor>(3, 4));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::PARTIAL_PREDICTION);
  EXPECT_FALSE(predictor->Predict(convreq).empty());
}

TEST_F(MixedDecodingPredictorTest, CallPredictForRequestMobile) {
  auto predictor1 = std::make_unique<MockPredictor>();
  auto predictor2 = std::make_unique<MockPredictor>();
  const std::vector<Result> results(2);
  EXPECT_CALL(*predictor1, Predict(_))
      .Times(AtMost(1))
      .WillOnce(Return(results));
  EXPECT_CALL(*predictor2, Predict(_))
      .Times(AtMost(1))
      .WillOnce(Return(results));

  auto predictor = std::make_unique<Predictor>(*modules_, std::move(predictor1),
                                               std::move(predictor2));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
  EXPECT_FALSE(predictor->Predict(convreq).empty());
}

class PredictorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    config_ = std::make_unique<config::Config>();
    config::ConfigHandler::GetDefaultConfig(config_.get());

    request_ = std::make_unique<commands::Request>();
    composer_ = std::make_unique<composer::Composer>(
        composer::Table::GetSharedDefaultTable(), *request_, *config_);
    auto modules = engine::ModulesPresetBuilder()
                       .PresetDictionary(std::make_unique<MockDictionary>())
                       .Build(std::make_unique<testing::MockDataManager>());
    CHECK_OK(modules);
    modules_ = std::move(modules.value());
  }

  ConversionRequest CreateConversionRequest(
      ConversionRequest::RequestType request_type) const {
    ConversionRequest::Options options = {.request_type = request_type};
    return ConversionRequestBuilder()
        .SetComposer(*composer_)
        .SetRequestView(*request_)
        .SetContextView(context_)
        .SetConfigView(*config_)
        .SetHistoryResultView(history_result_)
        .SetOptions(std::move(options))
        .Build();
  }

  std::unique_ptr<mozc::composer::Composer> composer_;
  std::unique_ptr<commands::Request> request_;
  std::unique_ptr<config::Config> config_;
  std::unique_ptr<engine::Modules> modules_;
  commands::Context context_;
  Result history_result_;
};

TEST_F(PredictorTest, AllPredictorsReturnTrue) {
  auto predictor = std::make_unique<Predictor>(
      *modules_, std::make_unique<NullPredictor>(true),
      std::make_unique<NullPredictor>(true));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
}

TEST_F(PredictorTest, MixedReturnValue) {
  auto predictor = std::make_unique<Predictor>(
      *modules_, std::make_unique<NullPredictor>(true),
      std::make_unique<NullPredictor>(false));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
  EXPECT_FALSE(predictor->Predict(convreq).empty());
}

TEST_F(PredictorTest, AllPredictorsReturnFalse) {
  auto predictor = std::make_unique<Predictor>(
      *modules_, std::make_unique<NullPredictor>(false),
      std::make_unique<NullPredictor>(false));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
  EXPECT_TRUE(predictor->Predict(convreq).empty());
}

TEST_F(PredictorTest, CallPredictorsForSuggestion) {
  const int suggestions_size =
      config::ConfigHandler::DefaultConfig().suggestions_size();
  auto predictor = std::make_unique<Predictor>(
      *modules_,
      // -1 as UserHistoryPredictor returns 1 result.
      std::make_unique<CheckCandSizeDictionaryPredictor>(suggestions_size - 1),
      std::make_unique<CheckCandSizeUserHistoryPredictor>(suggestions_size,
                                                          suggestions_size));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
  EXPECT_FALSE(predictor->Predict(convreq).empty());
}

TEST_F(PredictorTest, CallPredictorsForPrediction) {
  constexpr int kPredictionSize = 100;
  auto predictor = std::make_unique<Predictor>(
      *modules_,
      // -1 as UserHistoryPredictor returns 1 result.
      std::make_unique<CheckCandSizeDictionaryPredictor>(kPredictionSize - 1),
      std::make_unique<CheckCandSizeUserHistoryPredictor>(kPredictionSize,
                                                          kPredictionSize));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::PREDICTION);
  EXPECT_FALSE(predictor->Predict(convreq).empty());
}

TEST_F(PredictorTest, CallPredictForRequest) {
  auto predictor1 = std::make_unique<MockPredictor>();
  auto predictor2 = std::make_unique<MockPredictor>();
  std::vector<Result> results(1);
  EXPECT_CALL(*predictor1, Predict(_))
      .Times(AtMost(1))
      .WillOnce(Return(results));
  EXPECT_CALL(*predictor2, Predict(_))
      .Times(AtMost(1))
      .WillOnce(Return(results));

  auto predictor = std::make_unique<Predictor>(*modules_, std::move(predictor1),
                                               std::move(predictor2));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
  EXPECT_FALSE(predictor->Predict(convreq).empty());
}

TEST_F(PredictorTest, DisableAllSuggestion) {
  auto predictor1 = std::make_unique<NullPredictor>(true);
  auto predictor2 = std::make_unique<NullPredictor>(true);
  const auto* pred1 = predictor1.get();  // Keep the reference
  const auto* pred2 = predictor2.get();  // Keep the reference
  auto predictor = std::make_unique<Predictor>(*modules_, std::move(predictor1),
                                               std::move(predictor2));
  config_->set_presentation_mode(true);
  const ConversionRequest convreq1 =
      CreateConversionRequest(ConversionRequest::SUGGESTION);

  EXPECT_TRUE(predictor->Predict(convreq1).empty());
  EXPECT_FALSE(pred1->predict_called());
  EXPECT_FALSE(pred2->predict_called());

  config_->set_presentation_mode(false);
  const ConversionRequest convreq2 =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
  EXPECT_FALSE(predictor->Predict(convreq2).empty());
  EXPECT_TRUE(pred1->predict_called());
  EXPECT_TRUE(pred2->predict_called());
}

TEST_F(PredictorTest, Convert_NotConvertRequest) {
  auto predictor1 = std::make_unique<MockPredictor>();
  auto predictor2 = std::make_unique<MockPredictor>();

  EXPECT_CALL(*predictor1, Convert(_)).Times(0);
  EXPECT_CALL(*predictor2, Convert(_)).Times(0);

  auto predictor = std::make_unique<Predictor>(*modules_, std::move(predictor1),
                                               std::move(predictor2));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
  EXPECT_TRUE(predictor->Convert(convreq).empty());
}

TEST_F(PredictorTest, Convert_ConvertRequest) {
  auto predictor1 = std::make_unique<MockPredictor>();
  auto predictor2 = std::make_unique<MockPredictor>();

  std::vector<Result> expected_results(1);
  expected_results[0].value = "conversion_result";

  EXPECT_CALL(*predictor1, Convert(_)).Times(0);
  EXPECT_CALL(*predictor2, Convert(_))
      .Times(1)
      .WillOnce(Return(expected_results));

  auto predictor = std::make_unique<Predictor>(*modules_, std::move(predictor1),
                                               std::move(predictor2));
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::CONVERSION);

  std::vector<Result> results = predictor->Convert(convreq);
  ASSERT_EQ(results.size(), 1);
  EXPECT_EQ(results[0].value, "conversion_result");
}

TEST_F(MixedDecodingPredictorTest, FillPos) {
  auto mock_dictionary_predictor = std::make_unique<MockPredictor>();
  auto mock_history_predictor = std::make_unique<MockPredictor>();
  auto add_candidate = [](absl::string_view key, absl::string_view value,
                          int lid, int rid, int cost,
                          std::vector<Result>& results) {
    Result result;
    result.key = key;
    result.value = value;
    result.lid = lid;
    result.rid = rid;
    result.cost = cost;
    result.wcost = cost;
    results.emplace_back(std::move(result));
  };

  std::vector<Result> predictor_results, history_results;
  {
    add_candidate("key", "value", 0, 0, 1, predictor_results);
    add_candidate("key", "value", 2, 3, 100, predictor_results);
  }
  EXPECT_CALL(*mock_history_predictor, Predict(_))
      .WillOnce(Return(history_results));
  EXPECT_CALL(*mock_dictionary_predictor, Predict(_))
      .WillOnce(Return(predictor_results));

  auto predictor = std::make_unique<Predictor>(
      *modules_, std::move(mock_dictionary_predictor),
      std::move(mock_history_predictor));

  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
  const std::vector<Result> results = predictor->Predict(convreq);

  EXPECT_EQ(results.size(), 2);
  const Result& result = results[0];
  EXPECT_EQ(result.key, "key");
  EXPECT_EQ(result.value, "value");
  // lid and rid are filled from another result.
  EXPECT_EQ(result.lid, 2);
  EXPECT_EQ(result.rid, 3);
  // cost is not changed.
  EXPECT_EQ(result.cost, 1);
}

TEST_F(MixedDecodingPredictorTest, MixCandidates) {
  auto predict = [&](std::vector<Result> predictor_results,
                     std::vector<Result> history_results) {
    auto mock_dictionary_predictor = std::make_unique<MockPredictor>();
    auto mock_history_predictor = std::make_unique<MockPredictor>();

    EXPECT_CALL(*mock_history_predictor, Predict(_))
        .WillOnce(Return(std::move(history_results)));
    EXPECT_CALL(*mock_dictionary_predictor, Predict(_))
        .WillOnce(Return(std::move(predictor_results)));

    auto predictor = std::make_unique<Predictor>(
        *modules_, std::move(mock_dictionary_predictor),
        std::move(mock_history_predictor));

    const ConversionRequest convreq =
        CreateConversionRequest(ConversionRequest::SUGGESTION);
    return predictor->Predict(convreq);
  };

  auto is_top_no_deletable = [&](std::vector<Result> predictor_results,
                                 std::vector<Result> history_results) {
    const size_t expected_size =
        predictor_results.size() + history_results.size();
    const std::vector<Result> results =
        predict(std::move(predictor_results), std::move(history_results));
    EXPECT_EQ(results.size(), expected_size);
    return results[0].attributes & converter::Attribute::NO_DELETABLE;
  };

  {
    std::vector<Result> predictor_results(3), history_results(1);

    predictor_results[0].key = history_results[0].key = "key";
    predictor_results[0].value = history_results[0].value = "value";

    EXPECT_TRUE(is_top_no_deletable(std::move(predictor_results),
                                    std::move(history_results)));
  }

  {
    std::vector<Result> predictor_results(3), history_results(1);

    predictor_results[0].key = history_results[0].key = "key";

    // different value.
    predictor_results[0].value = "value1";
    history_results[0].value = "value2";

    EXPECT_FALSE(is_top_no_deletable(std::move(predictor_results),
                                     std::move(history_results)));
  }

  {
    // history size is > 1.
    std::vector<Result> predictor_results(3), history_results(2);

    predictor_results[0].key = history_results[0].key = "key";
    predictor_results[0].value = history_results[0].value = "value";

    EXPECT_FALSE(is_top_no_deletable(std::move(predictor_results),
                                     std::move(history_results)));
  }

  {
    // history top has WEAK_USER_HISTORY_PREDICTION attribute.
    std::vector<Result> predictor_results(1), history_results(1);

    predictor_results[0].value = "dic_value";
    history_results[0].value = "history_value";
    history_results[0].attributes |=
        converter::Attribute::WEAK_USER_HISTORY_PREDICTION;
    std::vector<Result> mixed_results =
        predict(std::move(predictor_results), std::move(history_results));

    // swapped.
    EXPECT_EQ(mixed_results[0].value, "dic_value");
    EXPECT_EQ(mixed_results[1].value, "history_value");
  }
}

TEST_F(MixedDecodingPredictorTest, DemoteWeakUserHistoryTest) {
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::SUGGESTION);
  // sets WEAK_USER_HISTORY_PREDICTION attributes to
  // the results[index], and call DemoteWeakUserHistory.
  auto demote = [&](absl::Span<const int> index) {
    std::vector<Result> results(5);
    for (int i = 0; i < results.size(); ++i) {
      results[i].value = absl::StrCat(i);
    }
    for (const int i : index) {
      results[i].attributes |=
          converter::Attribute::WEAK_USER_HISTORY_PREDICTION;
    }
    PredictorTestPeer::DemoteWeakUserHistory(convreq, absl::MakeSpan(results));
    std::vector<absl::string_view> v;
    for (int i = 0; i < results.size(); ++i) v.emplace_back(results[i].value);
    return absl::StrJoin(v, ",");
  };

  EXPECT_EQ(demote({}), "0,1,2,3,4");
  EXPECT_EQ(demote({0}), "1,0,2,3,4");
  EXPECT_EQ(demote({0, 1}), "2,0,1,3,4");
  EXPECT_EQ(demote({0, 1, 2}), "3,0,1,2,4");
  EXPECT_EQ(demote({0, 1, 2, 3}), "4,0,1,2,3");
  EXPECT_EQ(demote({0, 2}), "1,0,2,3,4");
  EXPECT_EQ(demote({0, 2, 3}), "1,0,2,3,4");
  EXPECT_EQ(demote({0, 3}), "1,0,2,3,4");
  EXPECT_EQ(demote({1}), "0,1,2,3,4");
  EXPECT_EQ(demote({1, 2}), "0,1,2,3,4");
  EXPECT_EQ(demote({1, 2, 3}), "0,1,2,3,4");
}

TEST_F(MixedDecodingPredictorTest, MixCandidatesWithWeakUserHistoryTest) {
  auto predictor = std::make_unique<Predictor>(
      *modules_, std::make_unique<NullPredictor>(true),
      std::make_unique<NullPredictor>(true));
  PredictorTestPeer peer(*predictor);
  // Case 1: Top history candidate is Non-weak ("今日は"), second is Weak
  // ("今日は言った"). Position 0 is already protected by "今日は", so
  // "今日は言った" remains at position 1 ahead of dictionary homophones.
  {
    composer_->SetPreeditTextForTestOnly("きょうは");
    const ConversionRequest convreq =
        CreateConversionRequest(ConversionRequest::SUGGESTION);

    std::vector<Result> history_results(2);
    history_results[0].key = "きょうは";
    history_results[0].value = "今日は";
    history_results[0].attributes |=
        converter::Attribute::USER_HISTORY_PREDICTION;

    history_results[1].key = "きょうはいった";
    history_results[1].value = "今日は言った";
    history_results[1].attributes |=
        (converter::Attribute::USER_HISTORY_PREDICTION |
         converter::Attribute::WEAK_USER_HISTORY_PREDICTION);

    std::vector<Result> dictionary_results(2);
    dictionary_results[0].key = "きょうは";
    dictionary_results[0].value = "教は";
    dictionary_results[1].key = "きょうは";
    dictionary_results[1].value = "京は";

    std::vector<Result> results = peer.MixCandidates(
        convreq, std::move(history_results), std::move(dictionary_results));

    ASSERT_EQ(results.size(), 4);
    EXPECT_EQ(results[0].value, "今日は");
    EXPECT_EQ(results[1].value, "今日は言った");
    EXPECT_EQ(results[2].value, "教は");
    EXPECT_EQ(results[3].value, "京は");
  }

  // Case 2: Top history candidate is Weak ("今日は駅に行った"). Only the first
  // non-weak candidate ("今日は駅に") is promoted to position 0, preserving
  // "今日は駅に行った" at position 1 ahead of other dictionary homophones.
  {
    composer_->SetPreeditTextForTestOnly("きょうはえきに");
    const ConversionRequest convreq =
        CreateConversionRequest(ConversionRequest::SUGGESTION);

    std::vector<Result> history_results(1);
    history_results[0].key = "きょうはえきにいった";
    history_results[0].value = "今日は駅に行った";
    history_results[0].attributes |=
        (converter::Attribute::USER_HISTORY_PREDICTION |
         converter::Attribute::WEAK_USER_HISTORY_PREDICTION);

    std::vector<Result> dictionary_results(2);
    dictionary_results[0].key = "きょうはえきに";
    dictionary_results[0].value = "今日は駅に";
    dictionary_results[1].key = "きょうはえきに";
    dictionary_results[1].value = "今日は液に";

    std::vector<Result> results = peer.MixCandidates(
        convreq, std::move(history_results), std::move(dictionary_results));

    ASSERT_EQ(results.size(), 3);
    EXPECT_EQ(results[0].value, "今日は駅に");
    EXPECT_EQ(results[1].value, "今日は駅に行った");
    EXPECT_EQ(results[2].value, "今日は液に");
  }
}

TEST_F(MixedDecodingPredictorTest,
       MixCandidatesFiltersStandaloneWeekdayFromUserHistory) {
  auto predictor = std::make_unique<Predictor>(
      *modules_, std::make_unique<NullPredictor>(true),
      std::make_unique<NullPredictor>(true));
  PredictorTestPeer peer(*predictor);

  request_->mutable_decoder_experiment_params()
      ->set_enable_weekday_zero_query_prediction(true);
  composer_->Reset();
  context_.set_preceding_text("9/16 (水)");
  const ConversionRequest convreq =
      CreateConversionRequest(ConversionRequest::PREDICTION);
  ASSERT_TRUE(convreq.IsZeroQuerySuggestion());

  std::vector<Result> history_results(2);
  history_results[0].key = "すい";
  history_results[0].value = " (水)";
  history_results[0].attributes |=
      converter::Attribute::USER_HISTORY_PREDICTION;
  history_results[1].key = "の";
  history_results[1].value = "の";
  history_results[1].attributes |=
      converter::Attribute::USER_HISTORY_PREDICTION;

  std::vector<Result> dictionary_results(2);
  dictionary_results[0].key = "すい";
  dictionary_results[0].value = " (水)";
  dictionary_results[1].key = "に";
  dictionary_results[1].value = "に";

  std::vector<Result> results = peer.MixCandidates(
      convreq, std::move(history_results), std::move(dictionary_results));

  ASSERT_EQ(results.size(), 2);
  EXPECT_EQ(results[0].value, "の");
  EXPECT_EQ(results[1].value, "に");
}

}  // namespace mozc::prediction
