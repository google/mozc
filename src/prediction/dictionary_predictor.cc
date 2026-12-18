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

#include "prediction/dictionary_predictor.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/strings/unicode.h"
#include "base/util.h"
#include "base/vlog.h"
#include "composer/composer.h"
#include "composer/query.h"
#include "config/character_form_manager.h"
#include "converter/attribute.h"
#include "converter/connector.h"
#include "converter/inner_segment.h"
#include "converter/segmenter.h"
#include "dictionary/pos_matcher.h"
#include "engine/modules.h"
#include "engine/supplemental_model_interface.h"
#include "prediction/decoder_util.h"
#include "prediction/number_decoder.h"
#include "prediction/realtime_decoder.h"
#include "prediction/result.h"
#include "prediction/result_filter.h"
#include "prediction/single_kanji_decoder.h"
#include "prediction/suggestion_filter.h"
#include "protocol/commands.pb.h"
#include "request/conversion_request.h"
#include "request/request_util.h"

namespace mozc::prediction {
namespace {

using ::mozc::commands::Request;
using ::mozc::composer::TypeCorrectedQuery;
using ::mozc::converter::Attribute;

bool IsDebug(const ConversionRequest& request) {
#ifndef NDEBUG
  return true;
#else   // NDEBUG
  return request.config().verbose_level() >= 1;
#endif  // NDEBUG
}

void AppendResults(std::vector<Result> src, std::vector<Result>* dst) {
  absl::c_move(src, std::back_inserter(*dst));
}

// Return true if the current keyboard is capable to type Latin characters
// regardless of actual input mode. QWERTY keyboard is the typical case.
bool IsQwertyMobileTable(const ConversionRequest& request) {
  const auto table = request.request().special_romanji_table();
  return (table == Request::QWERTY_MOBILE_TO_HIRAGANA ||
          table == Request::QWERTY_MOBILE_TO_HALFWIDTHASCII);
}

bool IsLanguageAwareInputEnabled(const ConversionRequest& request) {
  const auto lang_aware = request.request().language_aware_input();
  return lang_aware == Request::LANGUAGE_AWARE_SUGGESTION;
}

bool IsZeroQueryEnabled(const ConversionRequest& request) {
  return request.request().zero_query_suggestion();
}

bool IsTypingCorrectionEnabled(const ConversionRequest& request) {
  return request.config().use_typing_correction();
}

bool HasHistoryKeyLongerThanOrEqualTo(const ConversionRequest& request,
                                      size_t utf8_len) {
  return Util::CharsLen(request.converter_history_key(1)) >= utf8_len;
}

bool IsLongKeyForRealtimeCandidates(const ConversionRequest& request) {
  constexpr int kFewResultThreshold = 8;
  return Util::CharsLen(request.key()) >= kFewResultThreshold;
}

bool ShouldAggregateRealTimeConversionResults(
    const ConversionRequest& request) {
  constexpr size_t kMaxRealtimeKeySize = 300;  // 300 bytes in UTF8
  absl::string_view key = request.key();
  if (key.empty() || key.size() >= kMaxRealtimeKeySize) {
    // 1) If key is empty, realtime conversion doesn't work.
    // 2) If the key is too long, we'll hit a performance issue.
    return false;
  }

  return (request.request_type() == ConversionRequest::PARTIAL_SUGGESTION ||
          request.config().use_realtime_conversion() ||
          request_util::IsMixedConversionEnabled(request));
}

bool IsZipCodeRequest(const absl::string_view key) {
  if (key.empty()) {
    return false;
  }

  int num_chars = 0;
  for (const char32_t c : Utf8AsChars32(key)) {
    if (!('0' <= c && c <= '9') && (c != '-')) {
      return false;
    }
    ++num_chars;
  }

  return num_chars < 6;
}

bool IsNotExceedingCutoffThreshold(const ConversionRequest& request,
                                   absl::Span<const Result> results) {
  return results.size() <= GetCandidateCutoffThreshold(request.request_type());
}

template <typename... Args>
void AppendDescription(Result& result, Args&&... args) {
  absl::StrAppend(&result.description, result.description.empty() ? "" : " ",
                  std::forward<Args>(args)...);
}

void MaybeFixRealtimeTopCost(const ConversionRequest& request,
                             absl::Span<Result> results) {
  // Remember the minimum cost among those REALTIME
  // candidates that have the same key length as |request_key| so that we can
  // set a slightly smaller cost to REALTIME_TOP than these.
  int realtime_cost_min = Result::kInvalidCost;
  Result* realtime_top_result = nullptr;
  for (Result& result : results) {
    if (result.attributes & PredictionType::REALTIME_TOP) {
      realtime_top_result = &result;
    }

    // Update the minimum cost for REALTIME candidates that have the same key
    // length as request_key.
    if (result.attributes & PredictionType::REALTIME &&
        result.cost < realtime_cost_min &&
        result.key.size() == request.key().size()) {
      realtime_cost_min = result.cost;
    }
  }

  // Ensure that the REALTIME_TOP candidate has relatively smaller cost than
  // those of REALTIME candidates.
  if (realtime_top_result != nullptr &&
      realtime_cost_min != Result::kInvalidCost) {
    realtime_top_result->cost = std::max(0, realtime_cost_min - 10);
  }
}

}  // namespace

DictionaryPredictor::DictionaryPredictor(const engine::Modules& modules,
                                         const RealtimeDecoder& decoder)
    : decoder_(decoder),
      connector_(modules.GetConnector()),
      segmenter_(modules.GetSegmenter()),
      suggestion_filter_(modules.GetSuggestionFilter()),
      pos_matcher_(modules.GetPosMatcher()),
      general_symbol_id_(pos_matcher_.GetGeneralSymbolId()),
      modules_(modules),
      dictionary_decoder_(modules),
      handwriting_decoder_(modules, decoder),
      zero_query_decoder_(modules),
      english_decoder_(modules) {}

std::vector<Result> DictionaryPredictor::Predict(
    const ConversionRequest& request) const {
  if (request.request_type() == ConversionRequest::CONVERSION) {
    MOZC_VLOG(2) << "request type is CONVERSION";
    return {};
  }

  // TODO(taku): Separate DesktopPredictor and MixedDecodingPredictor.
  std::vector<Result> results;
  if (request_util::IsMixedConversionEnabled(request)) {
    results = AggregateResultsForMixedConversion(request);
    AppendResults(AggregateTypingCorrectedResultsForMixedConversion(request),
                  &results);
  } else {
    results = AggregateResultsForDesktop(request);
  }

  RewriteResultsForPrediction(request, absl::MakeSpan(results));

  MaybeRescoreResults(request, absl::MakeSpan(results));

  // `results` are no longer used.
  return RerankAndFilterResults(request, std::move(results));
}

void DictionaryPredictor::RewriteResultsForPrediction(
    const ConversionRequest& request, absl::Span<Result> results) const {
  // Mixed conversion is the feature that mixes prediction and
  // conversion, meaning that results may include the candidates whose
  // key is exactly the same as the composition.  This mode is used in mobile.
  const bool is_mixed_conversion =
      request_util::IsMixedConversionEnabled(request);

  if (is_mixed_conversion) {
    SetPredictionCostForMixedConversion(request, results);
  } else {
    SetPredictionCost(request, results);
  }

  MaybeFixRealtimeTopCost(request, results);
  RemoveMissSpelledCandidates(request, results);
}

std::vector<Result> DictionaryPredictor::AggregateResultsForMixedConversion(
    const ConversionRequest& request) const {
  DCHECK(request_util::IsMixedConversionEnabled(request));

  std::vector<Result> results;
  absl::string_view key = request.key();

  // Zero query prediction.
  if (request.IsZeroQuerySuggestion()) {
    if (IsZeroQueryEnabled(request)) {
      AppendResults(zero_query_decoder_.Decode(request), &results);
    }
    return results;
  }

  if (request.request_type() == ConversionRequest::SUGGESTION &&
      (!request.config().use_dictionary_suggest() || IsZipCodeRequest(key))) {
    return results;
  }

  // Always aggregate realtime results when mixed conversion mode.
  AggregateRealtime(
      request, GetRealtimeCandidateMaxSize(request),
      request.options().use_actual_converter_for_realtime_conversion, &results);

  // In partial suggestion or prediction, only realtime candidates are used.
  if (request.request_type() == ConversionRequest::PARTIAL_SUGGESTION ||
      request.request_type() == ConversionRequest::PARTIAL_PREDICTION) {
    return results;
  }

  // TODO(taku): Removes the dependency to `min_unigram_key_len`.
  // This variable is only used in this method.
  int min_unigram_key_len = 0;
  AggregateUnigram(request, &results, &min_unigram_key_len);

  if (IsNotExceedingCutoffThreshold(request, results)) {
    AppendResults(NumberDecoder(modules_.GetPosMatcher()).Decode(request),
                  &results);
  }

  constexpr int kMinHistoryKeyLen = 3;
  if (HasHistoryKeyLongerThanOrEqualTo(request, kMinHistoryKeyLen) &&
      !request.IsZeroQuerySuggestion()) {
    dictionary_decoder_.AggregateBigram(request, &results);
  }

  // `min_unigram_key_len` is only used here.
  const size_t key_len = Util::CharsLen(key);
  if (IsLanguageAwareInputEnabled(request) &&
      !request_util::IsLatinInputMode(request) &&
      IsQwertyMobileTable(request) && key_len >= min_unigram_key_len) {
    // QWERTY-Romaji mode to type Japanese. Handle the ごおgぇ -> Google.
    AppendResults(english_decoder_.DecodeUsingRawInput(request), &results);
  }

  if (request_util::IsAutoPartialSuggestionEnabled(request) &&
      IsNotExceedingCutoffThreshold(request, results)) {
    dictionary_decoder_.AggregatePrefix(request, &results);
  }

  // Always aggregate single kanji results when mixed conversion mode.
  AppendResults(SingleKanjiDecoder(modules_.GetPosMatcher(),
                                   modules_.GetSingleKanjiDictionary())
                    .Decode(request),
                &results);

  modules_.GetSupplementalModel().PopulateTypeCorrectedQuery(
      request, absl::MakeSpan(results));

  return results;
}

std::vector<Result> DictionaryPredictor::AggregateResultsForDesktop(
    const ConversionRequest& request) const {
  DCHECK(!request_util::IsMixedConversionEnabled(request));

  std::vector<Result> results;

  absl::string_view key = request.key();

  if (request.request_type() == ConversionRequest::SUGGESTION &&
      (!request.config().use_dictionary_suggest() || IsZipCodeRequest(key))) {
    return results;
  }

  if (ShouldAggregateRealTimeConversionResults(request)) {
    AggregateRealtime(
        request, GetRealtimeCandidateMaxSize(request),
        request.options().use_actual_converter_for_realtime_conversion,
        &results);
  }

  // Desktop mode never sets PARTIAL mode, so we may use DCHECK after the
  // refactoring.
  if (request.request_type() == ConversionRequest::PARTIAL_SUGGESTION ||
      request.request_type() == ConversionRequest::PARTIAL_PREDICTION) {
    return results;
  }

  int min_unigram_key_len = 0;
  AggregateUnigram(request, &results, &min_unigram_key_len);

  if (IsNotExceedingCutoffThreshold(request, results)) {
    AppendResults(NumberDecoder(modules_.GetPosMatcher()).Decode(request),
                  &results);
  }

  constexpr int kMinHistoryKeyLen = 3;
  if (HasHistoryKeyLongerThanOrEqualTo(request, kMinHistoryKeyLen)) {
    dictionary_decoder_.AggregateBigram(request, &results);
  }

  return results;
}

std::vector<Result>
DictionaryPredictor::AggregateTypingCorrectedResultsForMixedConversion(
    const ConversionRequest& request) const {
  constexpr int kDefaultMinTypingCorrectionKeyLen = 3;
  const int param_min_key_len = request.request()
                                    .decoder_experiment_params()
                                    .typing_correction_min_key_length();
  const int min_key_len = param_min_key_len > 0
                              ? param_min_key_len
                              : kDefaultMinTypingCorrectionKeyLen;
  const int key_len = Util::CharsLen(request.key());
  if (!IsTypingCorrectionEnabled(request) || key_len < min_key_len) {
    return {};
  }

  const std::optional<std::vector<TypeCorrectedQuery>> corrected =
      modules_.GetSupplementalModel().CorrectComposition(request);
  if (!corrected) {
    return {};
  }

  std::vector<Result> results;

  bool number_added = false;

  // Typing completions are not used for the keys shorter than the default
  // minimum length, as they are less reliable than the corrections. They are
  // filtered here rather than with typing_completion_start_length, which also
  // affects UserHistoryPredictor. CorrectComposition() results are cached and
  // shared with UserHistoryPredictor.
  const bool is_short_key = key_len < kDefaultMinTypingCorrectionKeyLen;

  for (const auto& query : corrected.value()) {
    if (is_short_key && (query.type & TypeCorrectedQuery::COMPLETION)) {
      continue;
    }
    absl::string_view key = query.correction;

    // Make ConversionRequest that uses conversion_segment(0).key() as typing
    // corrected key instead of ComposerData to avoid the original key from
    // being used during the candidate aggregation.
    // Kana modifier insensitive dictionary lookup is also disabled as
    // composition spellchecker has already fixed them.
    ConversionRequest::Options options = request.options();
    options.kana_modifier_insensitive_conversion = false;
    options.use_already_typing_corrected_key = true;

    // Populates all information, e.g., history segments, from `request`,
    // and overrides the options and key.
    const ConversionRequest corrected_request =
        ConversionRequestBuilder()
            .SetConversionRequestView(request)
            .SetOptions(std::move(options))
            .SetKey(key)
            .Build();

    std::vector<Result> corrected_results;

    // Since COMPLETION query already performs predictive lookup,
    // no need to run UNIGRAM and BIGRAM lookup.
    const bool is_realtime_only =
        (query.type & TypeCorrectedQuery::COMPLETION ||
         request.request_type() == ConversionRequest::PARTIAL_SUGGESTION ||
         request.request_type() == ConversionRequest::PARTIAL_PREDICTION);

    if (is_realtime_only) {
      constexpr int kRealtimeSize = 1;
      AggregateRealtime(corrected_request, kRealtimeSize,
                        /* insert_realtime_top_from_actual_converter= */ false,
                        &corrected_results);
    } else {
      int min_unigram_key_len = 0;
      AggregateUnigram(corrected_request, &corrected_results,
                       &min_unigram_key_len);

      constexpr int kRealtimeSize = 2;
      AggregateRealtime(corrected_request, kRealtimeSize,
                        /* insert_realtime_top_from_actual_converter= */ false,
                        &corrected_results);

      if (!request.IsZeroQuerySuggestion()) {
        dictionary_decoder_.AggregateBigram(corrected_request,
                                            &corrected_results);
      }

      if (!number_added) {
        const int prev_size = corrected_results.size();
        AppendResults(
            NumberDecoder(modules_.GetPosMatcher()).Decode(corrected_request),
            &corrected_results);
        number_added |= corrected_results.size() > prev_size;
      }
    }

    const auto* manager =
        config::CharacterFormManager::GetCharacterFormManager();

    // Appends the result with TYPING_CORRECTION attribute.
    for (Result& result : corrected_results) {
      PopulateTypeCorrectedQuery(query, &result);
      converter::RewriteCandidateValues(
          [manager](absl::string_view s) {
            return manager->ConvertConversionString(s);
          },
          &result);
      results.emplace_back(std::move(result));
    }
  }

  return results;
}

void DictionaryPredictor::AggregateUnigram(const ConversionRequest& request,
                                           std::vector<Result>* results,
                                           int* min_unigram_key_len) const {
  DCHECK(results);
  DCHECK(min_unigram_key_len);
  *min_unigram_key_len = 0;

  const size_t key_len = Util::CharsLen(request.key());
  if (key_len == 0) {
    return;
  }

  // User switches to Latin input mode type Latin characters or English words.
  // No need to perform Japanese decoding.
  if (request_util::IsLatinInputMode(request)) {
    // For SUGGESTION request in Desktop, We don't look up English words when
    // key length is one.
    const bool is_mixed_conversion =
      request_util::IsMixedConversionEnabled(request);
    const int min_key_len =
        (is_mixed_conversion ||
         request.request_type() == ConversionRequest::PREDICTION)
            ? 1
            : 2;
    *min_unigram_key_len = min_key_len;
    if (key_len >= min_key_len) {
      AppendResults(english_decoder_.Decode(request), results);
    }
    return;
  }

  if (request_util::IsHandwriting(request)) {
    const int min_key_len = 1;
    *min_unigram_key_len = min_key_len;
    if (key_len >= min_key_len) {
      AppendResults(handwriting_decoder_.Decode(request), results);
    }
    return;
  }

  dictionary_decoder_.AggregateUnigram(request, results, min_unigram_key_len);
}

void DictionaryPredictor::AggregateRealtime(
    const ConversionRequest& request, size_t realtime_candidates_size,
    bool insert_realtime_top_from_actual_converter,
    std::vector<Result>* results) const {
  DCHECK(results);

  ConversionRequest::Options options = request.options();
  options.max_conversion_candidates_size = realtime_candidates_size;
  options.use_actual_converter_for_realtime_conversion =
      insert_realtime_top_from_actual_converter;

  const ConversionRequest request_for_realtime =
      ConversionRequestBuilder()
          .SetConversionRequestView(request)
          .SetOptions(std::move(options))
          .Build();

  AppendResults(decoder_.Decode(request_for_realtime), results);
}

size_t DictionaryPredictor::GetRealtimeCandidateMaxSize(
    const ConversionRequest& request) {
  const ConversionRequest::RequestType request_type = request.request_type();
  DCHECK(request_type == ConversionRequest::PREDICTION ||
         request_type == ConversionRequest::SUGGESTION ||
         request_type == ConversionRequest::PARTIAL_PREDICTION ||
         request_type == ConversionRequest::PARTIAL_SUGGESTION);
  if (request.key().empty()) {
    return 0;
  }
  if (request_util::IsHandwriting(request)) {
    constexpr size_t kRealtimeCandidatesSizeForHandwriting = 3;
    return kRealtimeCandidatesSizeForHandwriting;
  }

  const size_t size_limit =
      request.options().max_dictionary_prediction_candidates_size;

  // Set the initial values to max_size and default_size.
  size_t max_size = size_limit;
  if (request.options().create_partial_candidates) {
    max_size = 20;
  }
  size_t default_size = 10;

  // Reduce the number of candidates for long key.
  if (IsLongKeyForRealtimeCandidates(request)) {
    max_size = 8;
    default_size = 5;
  }

  // Cap the numbers of candidates to the size limit.
  max_size = std::min(max_size, size_limit);
  default_size = std::min(default_size, size_limit);

  const bool mixed_conversion =
      request_util::IsMixedConversionEnabled(request);
  switch (request_type) {
    case ConversionRequest::PREDICTION:
      return mixed_conversion ? max_size : default_size;
    case ConversionRequest::SUGGESTION:
      // Fewer candidates are needed basically.
      // But on mixed_conversion mode we should behave like as conversion
      // mode.
      return mixed_conversion ? default_size : 1;
    case ConversionRequest::PARTIAL_PREDICTION:
      // This is kind of prediction so richer result than PARTIAL_SUGGESTION
      // is needed.
      return max_size;
    case ConversionRequest::PARTIAL_SUGGESTION:
      // PARTIAL_SUGGESTION works like as conversion mode so returning
      // some candidates is needed.
      return default_size;
    default:
      DLOG(FATAL) << "Unexpected request type: " << request_type;
      return 0;
  }
}

std::vector<Result> DictionaryPredictor::RerankAndFilterResults(
    const ConversionRequest& request, std::vector<Result> results) const {
  const bool cursor_at_tail =
      request.composer().GetCursor() == request.composer().GetLength();

  // Instead of sorting all the results, we construct a heap.
  // This is done in linear time and
  // we can pop as many results as we need efficiently.
  absl::c_make_heap(results, [](const Result& lhs, const Result& rhs) {
    return ResultCostLess()(rhs, lhs);
  });

  const size_t max_candidates_size = std::min<size_t>(
      request.options().max_dictionary_prediction_candidates_size,
      results.size());

  filter::ResultFilter filter(request, connector_, suggestion_filter_);

  absl::flat_hash_map<std::string, uint32_t> merged_attributes;
  if (IsDebug(request)) {
    for (const auto& result : results) {
      if (!result.removed) {
        merged_attributes[result.value] |= result.attributes;
      }
    }
  }

  std::vector<Result> final_results;

  for (size_t i = 0; i < results.size(); ++i) {
    std::pop_heap(results.begin(), results.end() - i,
                  [](const Result& lhs, const Result& rhs) {
                    return ResultCostLess()(rhs, lhs);
                  });
    Result& result = results[results.size() - i - 1];
    if (final_results.size() >= max_candidates_size ||
        result.cost >= Result::kInvalidCost) {
      break;
    }

    if (filter.ShouldRemove(result, final_results.size())) {
      continue;
    }

    if (final_results.empty()) {
      const std::shared_ptr<Result> prev_top =
          MaybeGetPreviousTopResult(result, request);
      if (prev_top && !filter.ShouldRemove(*prev_top, final_results.size())) {
        final_results.emplace_back(*prev_top);
      }
    }

    if ((result.attributes & Attribute::PARTIALLY_KEY_CONSUMED) &&
        cursor_at_tail) {
      result.attributes |= Attribute::AUTO_PARTIAL_SUGGESTION;
    }

    if ((!(result.attributes & Attribute::READING_CORRECTION) &&
         request_util::IsLatinInputMode(request)) ||
        (result.attributes & Attribute::SUFFIX_DICTIONARY)) {
      result.attributes |= Attribute::NO_VARIANTS_EXPANSION;
      result.attributes |= Attribute::NO_EXTRA_DESCRIPTION;
    }

    final_results.emplace_back(std::move(result));
  }

  MaybeApplyPostCorrection(request, final_results);

  if (IsDebug(request)) {
    for (auto& result : final_results) {
      const auto it = merged_attributes.find(result.value);
      const uint32_t types = it == merged_attributes.end() ? 0 : it->second;
      AppendDescription(result, GetPredictionTypeDebugString(types));
    }
  }

  return final_results;
}

void DictionaryPredictor::MaybeApplyPostCorrection(
    const ConversionRequest& request, std::vector<Result>& results) const {
  // b/363902660:
  // Stop applying post correction when handwriting mode.
  if (request_util::IsHandwriting(request)) {
    return;
  }

  // Apply PostCorrection.
  modules_.GetSupplementalModel().PostCorrect(request, results);
}

int DictionaryPredictor::CalculateSingleKanjiCostOffset(
    const ConversionRequest& request, uint16_t rid,
    absl::Span<const Result> results) const {
  // Make a map from reference value to min-cost result.
  // Reference entry:
  //  - single-char REALTIME or UNIGRAM entry
  //  - PREFIX or NUMBER entry
  // cost is calculated with LM cost (with prefix penalty)
  // When the reference is not found, Hiragana (value == key) entry will be used
  // as the fallback.
  absl::flat_hash_map<absl::string_view, int> min_cost_map;
  int fallback_cost = -1;
  for (const auto& result : results) {
    if (result.removed) {
      continue;
    }
    if (!(result.attributes & (prediction::REALTIME | prediction::UNIGRAM |
                               prediction::PREFIX | prediction::NUMBER))) {
      continue;
    }

    if (result.value == request.key()) {
      const int cost = GetLMCost(result, rid);
      if (fallback_cost == -1 || fallback_cost > cost) {
        fallback_cost = cost;
      }
    }

    if (((result.attributes & (prediction::REALTIME | prediction::UNIGRAM)) &&
         Util::CharsLen(result.value) != 1)) {
      continue;
    }
    int lm_cost = GetLMCost(result, rid);
    if (result.attributes & Attribute::PARTIALLY_KEY_CONSUMED) {
      lm_cost += CalculatePrefixPenalty(request, result);
    }
    const auto it = min_cost_map.find(result.value);
    if (it == min_cost_map.end()) {
      min_cost_map[result.value] = lm_cost;
      continue;
    }
    min_cost_map[result.value] = std::min(it->second, lm_cost);
  }

  // Use the wcost of the highest cost to calculate the single kanji cost
  // offset.
  int single_kanji_max_cost = 0;
  for (const auto& it : min_cost_map) {
    single_kanji_max_cost = std::max(single_kanji_max_cost, it.second);
  }
  single_kanji_max_cost = std::max(single_kanji_max_cost, fallback_cost);

  const int single_kanji_transition_cost =
      std::min(connector_.GetTransitionCost(rid, general_symbol_id_),
               connector_.GetTransitionCost(0, general_symbol_id_));
  const int wcost_diff =
      std::max(0, single_kanji_max_cost - single_kanji_transition_cost);
  const int kSingleKanjiPredictionCostOffset = 800;  // ~= 500*ln(5)
  return wcost_diff + kSingleKanjiPredictionCostOffset;
}

// Returns cost for |result| when it's transitioned from |rid|.  Suffix penalty
// is also added for non-realtime results.
int DictionaryPredictor::GetLMCost(const Result& result, int rid) const {
  const int cost_with_context = connector_.GetTransitionCost(rid, result.lid);

  int lm_cost = 0;

  if (result.attributes & Attribute::SUFFIX_DICTIONARY) {
    // We always respect the previous context to calculate the cost of SUFFIX.
    // Otherwise, the suffix that doesn't match the context will be promoted.
    lm_cost = cost_with_context + result.wcost;
  } else {
    // Sometimes transition cost is too high and causes a bug like b/18112966.
    // For example, "接続詞 が" -> "始まる 動詞,五段活用,基本形" has very large
    // cost and "始まる" is demoted.  To prevent such cases, ImmutableConverter
    // computes transition from BOS/EOS too; see
    // ImmutableConverterImpl::MakeLatticeNodesForHistorySegments().
    // Here, taking the minimum of |cost1| and |cost2| has a similar effect.
    const int cost_without_context =
        connector_.GetTransitionCost(0, result.lid);
    lm_cost = std::min(cost_with_context, cost_without_context) + result.wcost;
  }

  if (!(result.attributes & Attribute::REALTIME_CONVERSION)) {
    // Realtime conversion already adds prefix/suffix penalties to the result.
    // Note that we don't add prefix penalty the role of "bunsetsu" is
    // ambiguous on zero-query suggestion.
    lm_cost += segmenter_.GetSuffixPenalty(result.rid);
  }

  return lm_cost;
}

void DictionaryPredictor::SetPredictionCost(const ConversionRequest& request,
                                            absl::Span<Result> results) const {
  const int history_rid = request.converter_history_rid();

  const bool is_suggestion =
      (request.request_type() == ConversionRequest::SUGGESTION);

  // use the same scoring function for both unigram/bigram.
  // Bigram will be boosted because we pass the previous
  // key as a context information.
  const size_t history_key_len =
      Util::CharsLen(request.converter_history_key(1));
  const size_t request_key_len = Util::CharsLen(request.key());

  for (Result& result : results) {
    const int cost = GetLMCost(result, history_rid);
    size_t query_len = request_key_len;
    size_t key_len = Util::CharsLen(result.key);
    if (result.attributes & Attribute::BIGRAM) {
      query_len += history_key_len;
      key_len += history_key_len;
    }

    if (IsAggressiveSuggestion(query_len, key_len, cost, is_suggestion,
                               results.size())) {
      result.cost = Result::kInvalidCost;
      continue;
    }

    // cost = -500 * log(lang_prob(w) * (1 + remain_length))    -- (1)
    // where lang_prob(w) is a language model probability of the word "w", and
    // remain_length the length of key user must type to input "w".
    //
    // Example:
    // key/value = "とうきょう/東京"
    // user_input = "とう"
    // remain_length = len("とうきょう") - len("とう") = 3
    //
    // By taking the log of (1),
    // cost  = -500 [log(lang_prob(w)) + log(1 + ramain_length)]
    //       = -500 * log(lang_prob(w)) + 500 * log(1 + remain_length)
    //       = cost - 500 * log(1 + remain_length)
    // Because 500 * log(lang_prob(w)) = -cost.
    //
    // lang_prob(w) * (1 + remain_length) represents how user can reduce
    // the total types by choosing this candidate.
    // Before this simple algorithm, we have been using an SVM-base scoring,
    // but we stop usign it with the following reasons.
    // 1) Hard to maintain the ranking.
    // 2) Hard to control the final results of SVM.
    // 3) Hard to debug.
    // 4) Since we used the log(remain_length) as a feature,
    //    the new ranking algorithm and SVM algorithm was essentially
    //    the same.
    // 5) Since we used the length of value as a feature, we find
    //    inconsistencies between the conversion and the prediction
    //    -- the results of top prediction and the top conversion
    //    (the candidate shown after the space key) may differ.
    //
    // The new function brings consistent results. If two candidate
    // have the same reading (key), they should have the same cost bonus
    // from the length part. This implies that the result is reranked by
    // the language model probability as long as the key part is the same.
    // This behavior is basically the same as the converter.
    //
    // TODO(team): want find the best parameter instead of kCostFactor.
    constexpr int kCostFactor = 500;
    result.cost =
        cost - kCostFactor * log(1.0 + std::max<int>(0, key_len - query_len));
  }
}

void DictionaryPredictor::SetPredictionCostForMixedConversion(
    const ConversionRequest& request, absl::Span<Result> results) const {
  // ranking for mobile
  const int history_rid =
      request.converter_history_rid();  // 0 (BOS) is default

  // cost of the last history candidate.
  int prev_cost = request.converter_history_cost();
  if (prev_cost == 0) {
    // if prev_cost is set to be 0 for some reason, use default cost.
    prev_cost = 5000;
  }

  const int single_kanji_offset =
      CalculateSingleKanjiCostOffset(request, history_rid, results);

  for (Result& result : results) {
    int cost = GetLMCost(result, history_rid);
    MOZC_WORD_LOG(result, "GetLMCost: ", cost);
    if (result.lid == result.rid && !pos_matcher_.IsSuffixWord(result.rid) &&
        !pos_matcher_.IsFunctional(result.rid) &&
        !pos_matcher_.IsWeakCompoundVerbSuffix(result.rid)) {
      // TODO(b/242683049): It's better to define a new POS matcher rule once
      // we decide to make this behavior default.
      // Implementation note:
      // Suffix penalty is added in the above GetLMCost(), which is also used
      // for calculating non-mobile prediction cost. So we modify the cost
      // calculation here for now.
      cost -= segmenter_.GetSuffixPenalty(result.rid);
      MOZC_WORD_LOG(result, "Cancel Suffix Penalty: ", cost);
    }

    // Demote filtered word here, because they are not filtered for exact match.
    // Even for exact match, we don't want to show aggressive words with high
    // ranking.
    if (suggestion_filter_.IsBadSuggestion(result.value)) {
      // Cost penalty means for bad suggestion.
      // 3453 = 500 * log(1000)
      constexpr int kBadSuggestionPenalty = 3453;
      cost += kBadSuggestionPenalty;
      MOZC_WORD_LOG(result, "BadSuggestionPenalty: ", cost);
    }

    if (result.attributes & Attribute::BIGRAM) {
      // When user inputs "六本木" and there is an entry
      // "六本木ヒルズ" in the dictionary, we can suggest
      // "ヒルズ" as a ZeroQuery suggestion. In this case,
      // We can't calcurate the transition cost between "六本木"
      // and "ヒルズ". If we ignore the transition cost,
      // bigram-based suggestion will be overestimated.
      // Here we use kDefaultTransitionCost as an
      // transition cost between "六本木" and "ヒルズ". Currently,
      // the cost is basically the same as the cost between
      // "名詞,一般" and "名詞,一般".
      // TODO(taku): Adjust these parameters.
      // Seems the bigram is overestimated.
      constexpr int kDefaultTransitionCost = 1347;
      // Promoting bigram candidates.
      constexpr int kBigramBonus = 800;  // ~= 500*ln(5)
      cost += (kDefaultTransitionCost - kBigramBonus - prev_cost);
      // The bonus can make the cost negative and promotes bigram results
      // too much.
      // Align the cost here before applying other cost modifications.
      cost = std::max(1, cost);
      MOZC_WORD_LOG(result, "Bigram: ", cost);
    }

    if (result.attributes & Attribute::SINGLE_KANJI) {
      cost += single_kanji_offset;
      if (cost <= 0) {
        // single_kanji_offset can be negative.
        // cost should be larger than 0.
        cost = result.wcost + 1;
      }
      MOZC_WORD_LOG(result, "SingleKanji: ", cost);
    }

    if (result.attributes & Attribute::USER_DICTIONARY &&
        result.lid != general_symbol_id_) {
      // Decrease cost for words from user dictionary in order to promote them,
      // provided that it is not a general symbol (Note: emoticons are mapped to
      // general symbol).  Currently user dictionary words are evaluated 5 times
      // bigger in frequency, being capped by 1000 (this number is adhoc, so
      // feel free to adjust).
      constexpr int kUserDictionaryPromotionFactor = 804;  // 804 = 500 * log(5)
      constexpr int kUserDictionaryCostUpperLimit = 1000;
      cost = std::min(cost - kUserDictionaryPromotionFactor,
                      kUserDictionaryCostUpperLimit);
      MOZC_WORD_LOG(result, "User dictionary: ", cost);
    }

    // Demote predictive results for making exact candidates to have higher
    // ranking.
    // - Users expect the candidates for the input key on the candidates.
    // - We want to show candidates as many as possible in the limited
    //   candidates area.
    const size_t candidate_lookup_key_len = Util::CharsLen(request.key());
    const size_t candidate_key_len = Util::CharsLen(result.key);
    if (!(result.attributes & Attribute::SUFFIX_DICTIONARY) &&
        candidate_key_len > candidate_lookup_key_len) {
      const size_t predicted_key_len =
          candidate_key_len - candidate_lookup_key_len;
      // -500 * log(prob)
      // See also: mozc/converter/candidate_filter.cc
      const int predictive_penalty = 500 * log(50 * predicted_key_len);
      cost += predictive_penalty;
      MOZC_WORD_LOG(result, "Predictive: ", cost);
    }
    if (result.attributes & Attribute::PARTIALLY_KEY_CONSUMED) {
      const int prefix_penalty = CalculatePrefixPenalty(request, result);
      result.penalty += prefix_penalty;
      cost += prefix_penalty;
      MOZC_WORD_LOG(result, "Prefix: ", cost,
                    "; prefix penalty: ", prefix_penalty);
    }

    // Note that the cost is defined as -500 * log(prob).
    // Even after the ad hoc manipulations, cost must remain larger than 0.
    result.cost = std::max(1, cost);
    MOZC_WORD_LOG(result, "SetPredictionCost: ", result.cost);
  }
}

// static
void DictionaryPredictor::RemoveMissSpelledCandidates(
    const ConversionRequest& request, absl::Span<Result> results) {
  if (results.size() <= 1) {
    return;
  }

  const bool is_mixed_conversion =
      request_util::IsMixedConversionEnabled(request);
  const size_t request_key_len = Util::CharsLen(request.key());

  int spelling_correction_size = 5;
  for (size_t i = 0; i < results.size(); ++i) {
    Result& result = results[i];
    if (result.removed ||
        !(result.attributes & Attribute::READING_CORRECTION)) {
      continue;
    }

    // Only checks at most 5 spelling corrections to avoid the case
    // like all candidates have READING_CORRECTION.
    if (--spelling_correction_size == 0) {
      return;
    }

    std::vector<size_t> same_key_index, same_value_index;
    for (size_t j = 0; j < results.size(); ++j) {
      if (i == j) {
        continue;
      }
      const Result& target_result = results[j];
      if (target_result.removed ||
          (target_result.attributes & Attribute::READING_CORRECTION)) {
        continue;
      }
      if (target_result.key == result.key &&
          target_result.value == result.value) {
        continue;
      }
      if (target_result.key == result.key) {
        same_key_index.push_back(j);
      }
      if (target_result.value == result.value) {
        same_value_index.push_back(j);
      }
    }

    const bool is_kana_value =
        !result.value.empty() &&
        absl::c_all_of(Utf8AsChars32(result.value), [](char32_t cp) {
          const Util::ScriptType type = Util::GetScriptType(cp);
          return type == Util::HIRAGANA || type == Util::KATAKANA;
        });
    if (!is_kana_value) {
      // Non-kana reading corrections (e.g., "いちよう" -> "一応",
      // "いっけん" -> "一献") may share keys with valid homophones
      // (e.g., "一様", "一見"), and GetMissSpelledPosition returns key
      // length for non-kana values. Only drop the READING_CORRECTION entry
      // when a non-READING_CORRECTION candidate with a different key already
      // produced the same value (e.g., canonical reading or typing
      // correction).
      if (!same_value_index.empty()) {
        result.removed = true;
        MOZC_WORD_LOG(result, "Removed. Non-kana entry (same_value_index).");
      }
      continue;
    }

    // delete same_key_index and same_value_index
    if (!same_key_index.empty() && !same_value_index.empty()) {
      result.removed = true;
      MOZC_WORD_LOG(result, "Removed. same_(key|value)_index.");
      // Keep literal same-key candidates (e.g., "ビックバン") on mobile.
      if (!is_mixed_conversion) {
        for (const size_t k : same_key_index) {
          results[k].removed = true;
          MOZC_WORD_LOG(results[k], "Removed. same_(key|value)_index.");
        }
      }
    } else if (same_key_index.empty() && !same_value_index.empty()) {
      result.removed = true;
      MOZC_WORD_LOG(result, "Removed. same_value_index.");
    } else if (!same_key_index.empty() && same_value_index.empty()) {
      // Keep literal same-key candidates (e.g., "ビックバン") on mobile.
      if (!is_mixed_conversion) {
        for (const size_t k : same_key_index) {
          results[k].removed = true;
          MOZC_WORD_LOG(results[k], "Removed. same_key_index.");
        }
      }
      if (request_key_len <=
          filter::GetMissSpelledPosition(result.key, result.value)) {
        result.removed = true;
        MOZC_WORD_LOG(result, "Removed. Invalid MissSpelledPosition.");
      }
    }
  }
}

// static
bool DictionaryPredictor::IsAggressiveSuggestion(size_t query_len,
                                                 size_t key_len, int cost,
                                                 bool is_suggestion,
                                                 size_t total_candidates_size) {
  // Temporal workaround for fixing the problem where longer sentence-like
  // suggestions are shown when user input is very short.
  // "ただしい" => "ただしいけめんにかぎる"
  // "それでもぼ" => "それでもぼくはやっていない".
  // If total_candidates_size is small enough, we don't perform
  // special filtering. e.g., "せんとち" has only two candidates, so
  // showing "千と千尋の神隠し" is OK.
  // Also, if the cost is too small (< 5000), we allow to display
  // long phrases. Examples include "よろしくおねがいします".
  if (is_suggestion && total_candidates_size >= 10 && key_len >= 8 &&
      cost >= 5000 && query_len <= static_cast<size_t>(0.4 * key_len)) {
    return true;
  }

  return false;
}

int DictionaryPredictor::CalculatePrefixPenalty(
    const ConversionRequest& request, const Result& result) const {
  if (request.key() == result.key ||
      request.key().size() <= result.key.size()) {
    LOG(WARNING) << "Invalid prefix key: " << result.key;
    return 0;
  }

  absl::string_view suffix =
      absl::string_view(request.key()).substr(result.key.size());

  // The resdult of DecodeSuffix is cached.
  auto res = decoder_.DecodeSuffix(request, result.rid, suffix);
  int penalty = res.has_value() ? res.value().cost : Result::kInvalidCost;

  // In the previous CalculatePrefixPenalty code, we added the
  // transition cost from prefix.rid to suffix.lid. However, this treatment is
  // not precise. decoder_.Decode() returns the result of "unconstrained full
  // conversion" -- the transition cost from BOS and per-segment prefix penalty
  // are added to the result. Consequently, the penalty calculate in the
  // previous code was overestimated.
  //
  // By using decoder_.DecodeSuffix(), we can calculate the accurate suffix
  // cost using the prefix.rid as the BOS id and preventing to add prefix
  // penalty to the suffix. However, this treatment results in a lower penalty
  // than before. To handle this inconsistency, we add larger additional penalty
  // here. The default penalty is 5000.
  penalty += request.request()
                 .decoder_experiment_params()
                 .partial_candidate_cost_penalty();

  return penalty;
}

void DictionaryPredictor::MaybeRescoreResults(
    const ConversionRequest& request, absl::Span<Result> results) const {
  if (request_util::IsHandwriting(request)) {
    // We want to fix the first candidate for handwriting request.
    return;
  }

  if (IsDebug(request)) {
    for (Result& r : results) r.cost_before_rescoring = r.cost;
  }

  modules_.GetSupplementalModel().RescoreResults(request, results);
}

std::shared_ptr<Result> DictionaryPredictor::MaybeGetPreviousTopResult(
    const Result& current_top_result, const ConversionRequest& request) const {
  const int32_t max_diff = request.request()
                               .decoder_experiment_params()
                               .candidate_consistency_cost_max_diff();
  if (max_diff == 0) {
    return nullptr;
  }

  std::shared_ptr<Result> prev_top_result = prev_top_result_.load();

  // Updates the key length.
  const int cur_top_key_length = request.key().size();
  const int prev_top_key_length = prev_top_key_length_.exchange(
      cur_top_key_length);  // returns the old value.

  // Insert condition.
  // 1. 0 < prev key length < current key length (incrementally character is
  //    added)
  // 2. cost diff is less than max_diff.
  // 3. current key is non-empty and shorter than previous key.
  // 4. current key is the prefix of previous key.
  // 5. current result is not a partial suggestion.
  if (prev_top_result && 0 < prev_top_key_length &&
      prev_top_key_length < cur_top_key_length &&
      !current_top_result.key.empty() &&
      current_top_result.key.size() < prev_top_result->key.size() &&
      std::abs(current_top_result.cost - prev_top_result->cost) < max_diff &&
      !(current_top_result.attributes & Attribute::PARTIALLY_KEY_CONSUMED) &&
      prev_top_result->key.starts_with(current_top_result.key)) {
    // Do not need to remember the previous key as `prev_top_result` is still
    // top result.
    return prev_top_result;
  }

  // Remembers the top result.
  prev_top_result_.store(std::make_shared<Result>(current_top_result));

  return nullptr;
}

}  // namespace mozc::prediction
