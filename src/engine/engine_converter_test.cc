// Copyright 2010-2021, Google Inc.
// Copyright 2026, Masahito Suzuki.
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

// Tests for session converter.
//
// Note that we have a lot of tests which assume that the converter fills
// T13Ns. If you want to add test case related to T13Ns, please make sure
// you set T13Ns to the result for a mock converter.

#include "engine/engine_converter.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/log/check.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/port.h"
#include "base/util.h"
#include "composer/composer.h"
#include "composer/table.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/converter_mock.h"
#include "converter/inner_segment.h"
#include "converter/segments.h"
#include "converter/segments_matchers.h"
#include "data_manager/testing/mock_data_manager.h"
#include "engine/candidate_list.h"
#include "engine/commit_record.h"
#include "engine/engine_converter_interface.h"
#include "engine/supplemental_model_mock.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "request/request_test_util.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/testing_util.h"
#include "transliteration/transliteration.h"

namespace mozc {
namespace engine {
namespace {

using ::mozc::commands::Context;
using ::mozc::commands::Request;
using ::mozc::config::Config;
using ::testing::_;
using ::testing::DoAll;
using ::testing::Eq;
using ::testing::Invoke;
using ::testing::Mock;
using ::testing::Pointee;
using ::testing::Property;
using ::testing::Return;
using ::testing::SaveArg;
using ::testing::SaveArgPointee;
using ::testing::SetArgPointee;

constexpr char kChars_Aiueo[] = "あいうえお";
constexpr char kChars_Mo[] = "も";
constexpr char kChars_Mozuku[] = "もずく";
constexpr char kChars_Mozukusu[] = "もずくす";
constexpr char kChars_Momonga[] = "ももんが";
}  // namespace

void AddSegmentWithSingleCandidate(Segments* segments, absl::string_view key,
                                   absl::string_view value) {
  Segment* seg = segments->add_segment();
  seg->set_key(key);
  converter::Candidate* cand = seg->add_candidate();
  cand->key.assign(key.data(), key.size());
  cand->content_key = cand->key;
  cand->value.assign(value.data(), value.size());
  cand->content_value = cand->value;
}

class EngineConverterTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    config_ = std::make_shared<Config>();
    config_->set_use_cascading_window(true);
    request_ = std::make_shared<Request>();

    table_ = std::make_shared<composer::Table>();
    table_->InitializeWithRequestAndConfig(*request_, *config_);
    composer_ =
        std::make_unique<composer::Composer>(table_, *request_, *config_);
  }

  void TearDown() override {
    table_.reset();
    composer_.reset();
  }

  static void GetSegments(const EngineConverter& converter, Segments* dest) {
    CHECK(dest);
    *dest = converter.segments_;
  }

  static const Segments& GetSegments(const EngineConverter& converter) {
    return converter.segments_;
  }

  static void SetSegments(const Segments& src, EngineConverter* converter) {
    CHECK(converter);
    converter->segments_ = src;
  }

  static const commands::Result& GetResult(const EngineConverter& converter) {
    return converter.result_;
  }

  static const CandidateList& GetCandidateList(
      const EngineConverter& converter) {
    return converter.candidate_list_;
  }

  static EngineConverterInterface::State GetState(
      const EngineConverter& converter) {
    return converter.state_;
  }

  static void SetState(EngineConverterInterface::State state,
                       EngineConverter* converter) {
    converter->state_ = state;
  }

  static size_t GetSegmentIndex(const EngineConverter& converter) {
    return converter.segment_index_;
  }

  static bool IsCandidateListVisible(const EngineConverter& converter) {
    return converter.candidate_list_visible_;
  }

  static const commands::Request& GetRequest(const EngineConverter& converter) {
    return *converter.request_;
  }

  static void GetPreedit(const EngineConverter& converter, size_t index,
                         size_t size, std::string* conversion) {
    converter.GetPreedit(index, size, conversion);
  }

  static void GetConversion(const EngineConverter& converter, size_t index,
                            size_t size, std::string* conversion) {
    converter.GetConversion(index, size, conversion);
  }

  static size_t GetSegmentSpan(const EngineConverter& converter,
                               size_t segment_index) {
    return converter.GetSegmentSpan(segment_index);
  }

  static bool IsFullSentenceCandidateSelected(
      const EngineConverter& converter) {
    return converter.IsFullSentenceCandidateSelected();
  }

  static void AppendCandidateList(ConversionRequest::RequestType request_type,
                                  EngineConverter* converter) {
    ConversionRequest::Options unused_options;
    converter->SetRequestType(request_type, unused_options);
    converter->AppendCandidateList();
  }

  // set result for "あいうえお"
  static void SetAiueo(Segments* segments) {
    segments->Clear();
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments->add_segment();
    segment->set_key("あいうえお");
    candidate = segment->add_candidate();
    candidate->key = "あいうえお";
    candidate->content_key = candidate->key;
    candidate->value = candidate->key;
    candidate->content_value = candidate->value;
    candidate = segment->add_candidate();
    candidate->key = "あいうえお";
    candidate->content_key = candidate->key;
    candidate->value = "アイウエオ";
    candidate->content_value = candidate->value;
  }

  // set result for "かまぼこのいんぼう"
  static void SetKamaboko(Segments* segments) {
    Segment* segment;
    converter::Candidate* candidate;

    segments->Clear();
    segment = segments->add_segment();

    segment->set_key("かまぼこの");
    candidate = segment->add_candidate();
    candidate->key = "かまぼこの";
    candidate->content_key = candidate->key;
    candidate->value = "かまぼこの";
    candidate->content_value = candidate->value;
    candidate = segment->add_candidate();
    candidate->key = "かまぼこの";
    candidate->content_key = candidate->key;
    candidate->value = "カマボコの";
    candidate->content_value = candidate->value;
    segment = segments->add_segment();
    segment->set_key("いんぼう");
    candidate = segment->add_candidate();
    candidate->key = "いんぼう";
    candidate->content_key = candidate->key;
    candidate->value = "陰謀";
    candidate->content_value = candidate->value;
    candidate = segment->add_candidate();
    candidate->key = "いんぼう";
    candidate->content_key = candidate->key;
    candidate->value = "印房";
    candidate->content_value = candidate->value;

    // Set dummy T13Ns
    std::vector<converter::Candidate>* meta_candidates =
        segment->mutable_meta_candidates();
    meta_candidates->resize(transliteration::NUM_T13N_TYPES);
    for (size_t i = 0; i < transliteration::NUM_T13N_TYPES; ++i) {
      meta_candidates->at(i).value = segment->key();
      meta_candidates->at(i).content_value = segment->key();
      meta_candidates->at(i).content_key = segment->key();
    }
  }

  // set T13N candidates to segments using composer
  static void FillT13Ns(Segments* segments,
                        const composer::Composer* composer) {
    size_t composition_pos = 0;
    for (Segment& segment : segments->conversion_segments()) {
      const size_t composition_len = Util::CharsLen(segment.key());
      std::vector<std::string> t13ns;
      composer->GetSubTransliterations(composition_pos, composition_len,
                                       &t13ns);
      std::vector<converter::Candidate>* meta_candidates =
          segment.mutable_meta_candidates();
      meta_candidates->resize(transliteration::NUM_T13N_TYPES);
      for (size_t j = 0; j < transliteration::NUM_T13N_TYPES; ++j) {
        meta_candidates->at(j).value = t13ns[j];
        meta_candidates->at(j).content_value = t13ns[j];
        meta_candidates->at(j).key = segment.key();
        meta_candidates->at(j).content_key = segment.key();
      }
      composition_pos += composition_len;
    }
  }

  // Sets the result for "like"
  void SetLike(Segments* segments) {
    composer_->InsertCharacterKeyAndPreedit("li", "ぃ");
    composer_->InsertCharacterKeyAndPreedit("ke", "け");

    Segment* segment;
    converter::Candidate* candidate;

    segments->Clear();
    segment = segments->add_segment();

    segment->set_key("ぃ");
    candidate = segment->add_candidate();
    candidate->value = "ぃ";

    candidate = segment->add_candidate();
    candidate->value = "ィ";

    segment = segments->add_segment();
    segment->set_key("け");
    candidate = segment->add_candidate();
    candidate->value = "家";
    candidate = segment->add_candidate();
    candidate->value = "け";

    FillT13Ns(segments, composer_.get());
  }

  static Segments GetSegmentsTest() {
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("てすと");
    candidate = segment->add_candidate();
    candidate->value = "テスト";
    candidate->key = "てすと";
    candidate->content_key = "てすと";
    return segments;
  }

  static void InsertASCIISequence(absl::string_view text,
                                  composer::Composer* composer) {
    for (size_t i = 0; i < text.size(); ++i) {
      commands::KeyEvent key;
      key.set_key_code(text[i]);
      composer->InsertCharacterKeyEvent(key);
    }
  }

  static void ExpectSameEngineConverter(const EngineConverter& lhs,
                                        const EngineConverter& rhs) {
    EXPECT_EQ(lhs.IsActive(), rhs.IsActive());
    EXPECT_EQ(IsCandidateListVisible(lhs), IsCandidateListVisible(rhs));
    EXPECT_EQ(GetSegmentIndex(lhs), GetSegmentIndex(rhs));

    EXPECT_EQ(lhs.conversion_preferences().use_history,
              rhs.conversion_preferences().use_history);
    EXPECT_EQ(IsCandidateListVisible(lhs), IsCandidateListVisible(rhs));

    Segments segments_lhs, segments_rhs;
    GetSegments(lhs, &segments_lhs);
    GetSegments(rhs, &segments_rhs);
    EXPECT_EQ(segments_lhs.segments_size(), segments_rhs.segments_size());
    for (size_t i = 0; i < segments_lhs.segments_size(); ++i) {
      const Segment& segment_lhs = segments_lhs.segment(i);
      const Segment& segment_rhs = segments_rhs.segment(i);
      EXPECT_EQ(segment_lhs.key(), segment_rhs.key()) << " i=" << i;
      EXPECT_EQ(segment_lhs.segment_type(), segment_rhs.segment_type())
          << " i=" << i;
      EXPECT_EQ(segment_lhs.candidates_size(), segment_rhs.candidates_size());
    }

    const CandidateList& candidate_list_lhs = GetCandidateList(lhs);
    const CandidateList& candidate_list_rhs = GetCandidateList(rhs);
    EXPECT_EQ(candidate_list_lhs.name(), candidate_list_rhs.name());
    EXPECT_EQ(candidate_list_lhs.page_size(), candidate_list_rhs.page_size());
    EXPECT_EQ(candidate_list_lhs.size(), candidate_list_rhs.size());
    EXPECT_EQ(candidate_list_lhs.last_index(), candidate_list_rhs.last_index());
    EXPECT_EQ(candidate_list_lhs.focused_id(), candidate_list_rhs.focused_id());
    EXPECT_EQ(candidate_list_lhs.focused_index(),
              candidate_list_rhs.focused_index());
    EXPECT_EQ(candidate_list_lhs.focused(), candidate_list_rhs.focused());

    for (int i = 0; i < candidate_list_lhs.size(); ++i) {
      const Candidate& candidate_lhs = candidate_list_lhs.candidate(i);
      const Candidate& candidate_rhs = candidate_list_rhs.candidate(i);
      EXPECT_EQ(candidate_lhs.id(), candidate_rhs.id());
      EXPECT_EQ(candidate_lhs.attributes(), candidate_rhs.attributes());
      EXPECT_EQ(candidate_lhs.HasSubcandidateList(),
                candidate_rhs.HasSubcandidateList());
      if (candidate_lhs.HasSubcandidateList()) {
        EXPECT_EQ(candidate_lhs.subcandidate_list().size(),
                  candidate_rhs.subcandidate_list().size());
      }
    }

    EXPECT_PROTO_EQ(GetResult(lhs), GetResult(rhs));
    EXPECT_PROTO_EQ(GetRequest(lhs), GetRequest(rhs));
  }

  static ::testing::AssertionResult ExpectSelectedCandidateIndices(
      const char*, const char*, const EngineConverter& converter,
      absl::Span<const int> expected) {
    absl::Span<const int> actual = converter.selected_candidate_indices_;

    if (expected.size() != actual.size()) {
      return ::testing::AssertionFailure()
             << "Indices size mismatch.\n"
             << "Expected: " << expected.size() << "\n"
             << "Actual:   " << actual.size();
    }

    for (size_t i = 0; i < expected.size(); ++i) {
      if (expected[i] != actual[i]) {
        return ::testing::AssertionFailure()
               << "Index mismatch.\n"
               << "Expected: " << expected[i] << "\n"
               << "Actual:   " << actual[i];
      }
    }

    return ::testing::AssertionSuccess();
  }

  static void SetCommandCandidate(Segments* segments, int segment_index,
                                  int candidate_index,
                                  converter::Candidate::Command command) {
    segments->mutable_conversion_segment(segment_index)
        ->mutable_candidate(candidate_index)
        ->attributes |= converter::Attribute::COMMAND_CANDIDATE;
    segments->mutable_conversion_segment(segment_index)
        ->mutable_candidate(candidate_index)
        ->command = command;
  }

  std::unique_ptr<composer::Composer> composer_;
  std::shared_ptr<composer::Table> table_;
  std::shared_ptr<Request> request_;
  std::shared_ptr<Config> config_;

 private:
  const testing::MockDataManager mock_data_manager_;
};

#define EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, indices) \
  EXPECT_PRED_FORMAT2(ExpectSelectedCandidateIndices, converter, indices);

TEST_F(EngineConverterTest, Convert) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  std::vector<int> expected_indices;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());
  expected_indices.push_back(0);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
  EXPECT_TRUE(output.has_preedit());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Preedit& conversion = output.preedit();
  EXPECT_EQ(conversion.segment_size(), 1);
  EXPECT_EQ(conversion.segment(0).annotation(),
            commands::Preedit::Segment::HIGHLIGHT);
  EXPECT_EQ(conversion.segment(0).value(), kChars_Aiueo);
  EXPECT_EQ(conversion.segment(0).key(), kChars_Aiueo);

  // Converter should be active before submission
  EXPECT_TRUE(converter.IsActive());
  EXPECT_FALSE(IsCandidateListVisible(converter));

  converter.Commit(*composer_, Context::default_instance());
  composer_->Reset();
  output.Clear();
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_FALSE(output.has_preedit());
  EXPECT_FALSE(output.has_candidate_window());
  expected_indices.clear();
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  const commands::Result& result = output.result();
  EXPECT_EQ(result.value(), kChars_Aiueo);
  EXPECT_EQ(result.key(), kChars_Aiueo);

  // Converter should be inactive after submission
  EXPECT_FALSE(converter.IsActive());
  EXPECT_FALSE(IsCandidateListVisible(converter));
}

TEST_F(EngineConverterTest, ConvertWithSpellingCorrection) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    segments.mutable_conversion_segment(0)->mutable_candidate(0)->attributes |=

        converter::Attribute::READING_CORRECTION;
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());
  EXPECT_TRUE(IsCandidateListVisible(converter));
}

TEST_F(EngineConverterTest, ConvertWithA11yTalkbackEnabled) {
  request_->set_is_a11y_talkback_enabled(true);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());
  EXPECT_TRUE(IsCandidateListVisible(converter));
}

TEST_F(EngineConverterTest, ConvertToTransliteration) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterKeyAndPreedit("aiueo", kChars_Aiueo);
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  std::vector<int> expected_indices = {0};
  {  // Check the conversion #1
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "aiueo");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  {  // Check the conversion #2
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "AIUEO");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  {  // Check the conversion #3
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ＡＩＵＥＯ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  converter.Commit(*composer_, Context::default_instance());
}

TEST_F(EngineConverterTest, ConvertToTransliterationWithMultipleSegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  {
    Segments segments;
    SetLike(&segments);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  // Convert
  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices = {0, 0};
  {  // Check the conversion #1
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 2);
    EXPECT_EQ(conversion.segment(0).value(), "ぃ");
    EXPECT_EQ(conversion.segment(1).value(), "家");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  // Convert to half-width alphanumeric.
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  {  // Check the conversion #2
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 2);
    EXPECT_EQ(conversion.segment(0).value(), "li");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, ConvertToTransliterationWithoutCascadigWindow) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    {
      Segment* segment;
      converter::Candidate* candidate;
      segment = segments.add_segment();
      segment->set_key("dvd");
      candidate = segment->add_candidate();
      candidate->value = "dvd";
      candidate = segment->add_candidate();
      candidate->value = "DVD";
    }
    {  // Set OperationPreferences
      converter.set_use_cascading_window(false);
      converter.set_selection_shortcut(config::Config::NO_SHORTCUT);
    }
    composer_->InsertCharacterKeyAndPreedit("dvd", "ｄｖｄ");
    FillT13Ns(&segments, composer_.get());

    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  std::vector<int> expected_indices = {0};
  {  // Check the conversion #1
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｄｖｄ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  {  // Check the conversion #2
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ＤＶＤ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  {  // Check the conversion #3
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "Ｄｖｄ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, MultiSegmentsConversion) {
  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";

  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    composer_->InsertCharacterPreedit(kKamabokono + kInbou);
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices = {0, 0};
  {
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    ASSERT_EQ(conversion.segment_size(), 2);
    EXPECT_EQ(conversion.segment(0).annotation(),
              commands::Preedit::Segment::HIGHLIGHT);
    EXPECT_EQ(conversion.segment(0).key(), kKamabokono);
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);

    EXPECT_EQ(conversion.segment(1).annotation(),
              commands::Preedit::Segment::UNDERLINE);
    EXPECT_EQ(conversion.segment(1).key(), kInbou);
    EXPECT_EQ(conversion.segment(1).value(), "陰謀");
  }

  // Test for candidates [CandidateNext]
  EXPECT_FALSE(IsCandidateListVisible(converter));
  converter.CandidateNext(*composer_);
  expected_indices[0] += 1;
  {
    EXPECT_TRUE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  // Test for candidates [CandidatePrev]
  converter.CandidatePrev();
  expected_indices[0] -= 1;
  {
    EXPECT_TRUE(IsCandidateListVisible(converter));
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 0);
    EXPECT_EQ(candidate_window.candidate(0).value(), kKamabokono);
    EXPECT_EQ(candidate_window.candidate(1).value(), "カマボコの");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusRight]
  converter.SegmentFocusRight();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 1);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "陰謀");
    EXPECT_EQ(candidate_window.candidate(1).value(), "印房");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusLeft]
  converter.SegmentFocusLeft();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 0);
    EXPECT_EQ(candidate_window.candidate(0).value(), kKamabokono);
    EXPECT_EQ(candidate_window.candidate(1).value(), "カマボコの");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusLeft] at the head of segments.
  // http://b/2990134
  // Focus changing at the tail of segments to right,
  // and at the head of segments to left, should work.
  converter.SegmentFocusLeft();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 1);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "陰謀");
    EXPECT_EQ(candidate_window.candidate(1).value(), "印房");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusRight] at the tail of segments.
  // http://b/2990134
  // Focus changing at the tail of segments to right,
  // and at the head of segments to left, should work.
  converter.SegmentFocusRight();
  {
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 0);
    EXPECT_EQ(candidate_window.candidate(0).value(), kKamabokono);
    EXPECT_EQ(candidate_window.candidate(1).value(), "カマボコの");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for candidate motion. [CandidateNext]
  converter.SegmentFocusRight();  // Focus to the last segment.
  EXPECT_EQ(GetSegmentIndex(converter), 1);
  converter.CandidateNext(*composer_);
  expected_indices[1] += 1;
  {
    EXPECT_TRUE(IsCandidateListVisible(converter));
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 1);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "陰謀");
    EXPECT_EQ(candidate_window.candidate(1).value(), "印房");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);
    EXPECT_EQ(conversion.segment(1).value(), "印房");
  }

  // Test for segment motion again [SegmentFocusLeftEdge] [SegmentFocusLast]
  // The positions of "陰謀" and "印房" should be swapped.
  {
    Segments fixed_segments;
    SetKamaboko(&fixed_segments);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    ASSERT_EQ(fixed_segments.segment(1).candidate(0).value, "陰謀");
    ASSERT_EQ(fixed_segments.segment(1).candidate(1).value, "印房");
    // swap the values.
    fixed_segments.mutable_segment(1)->mutable_candidate(0)->value.swap(
        fixed_segments.mutable_segment(1)->mutable_candidate(1)->value);
    ASSERT_EQ(fixed_segments.segment(1).candidate(0).value, "印房");
    ASSERT_EQ(fixed_segments.segment(1).candidate(1).value, "陰謀");
    EXPECT_CALL(*mock_converter, CommitSegmentValue(_, _, _))
        .WillRepeatedly(DoAll(SetArgPointee<0>(fixed_segments), Return(true)));
  }
  converter.SegmentFocusLeftEdge();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SegmentFocusLast();
    EXPECT_EQ(GetSegmentIndex(converter), 1);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "印房");

    EXPECT_EQ(candidate_window.candidate(1).value(), "陰謀");

    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);
    EXPECT_EQ(conversion.segment(1).value(), "印房");
  }

  converter.Commit(*composer_, Context::default_instance());
  expected_indices.clear();
  {
    composer_->Reset();
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "かまぼこの印房");
    EXPECT_EQ(result.key(), "かまぼこのいんぼう");
    EXPECT_FALSE(converter.IsActive());
  }
}

TEST_F(EngineConverterTest, Transliterations) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterKeyAndPreedit("h", "く");
  composer_->InsertCharacterKeyAndPreedit("J", "ま");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("くま");
    segment->add_candidate()->value = "クマー";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices;
  expected_indices.push_back(0);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Move to the t13n list.
  converter.CandidateNext(*composer_);
  expected_indices[0] = -1;
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
  EXPECT_TRUE(output.has_preedit());
  EXPECT_TRUE(output.has_candidate_window());

  const commands::CandidateWindow& candidate_window = output.candidate_window();
  EXPECT_EQ(candidate_window.size(), 2);  // one candidate + one t13n sub list.
  EXPECT_EQ(candidate_window.focused_index(), 1);
  EXPECT_EQ(candidate_window.candidate(1).value(), "そのほかの文字種");

  std::vector<std::string> t13ns;
  composer_->GetTransliterations(&t13ns);

  EXPECT_TRUE(candidate_window.has_sub_candidate_window());
  EXPECT_EQ(candidate_window.sub_candidate_window().size(), t13ns.size());
  EXPECT_EQ(candidate_window.sub_candidate_window().candidate_size(), 9);

  for (size_t i = 0;
       i < candidate_window.sub_candidate_window().candidate_size(); ++i) {
    EXPECT_EQ(candidate_window.sub_candidate_window().candidate(i).value(),
              t13ns[i]);
  }
}

TEST_F(EngineConverterTest, T13NWithResegmentation) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    CHECK(segment);
    segment->set_key("かまぼこの");
    candidate = segment->add_candidate();
    CHECK(candidate);
    candidate->value = "かまぼこの";

    segment = segments.add_segment();
    CHECK(segment);
    segment->set_key("いんぼう");
    candidate = segment->add_candidate();
    CHECK(candidate);
    candidate->value = "いんぼう";

    InsertASCIISequence("kamabokonoinbou", composer_.get());
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  std::vector<int> expected_indices = {0, 0};
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Test for segment motion. [SegmentFocusRight]
  converter.SegmentFocusRight();
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  // Shrink segment
  {
    Segments segments;
    Segment* segment;
    converter::Candidate* candidate;

    segments.Clear();
    segment = segments.add_segment();

    segment->set_key("かまぼこの");
    candidate = segment->add_candidate();
    candidate->value = "かまぼこの";
    candidate = segment->add_candidate();
    candidate->value = "カマボコの";

    segment = segments.add_segment();
    segment->set_key("いんぼ");
    candidate = segment->add_candidate();
    candidate->value = "インボ";

    segment = segments.add_segment();
    segment->set_key("う");
    candidate = segment->add_candidate();
    candidate->value = "ウ";

    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, ResizeSegment(_, _, _, _))
        .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  }
  converter.SegmentWidthShrink(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices.push_back(0);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Convert to half katakana. Expected index should be 0.
  converter.ConvertToTransliteration(*composer_,
                                     transliteration::HALF_KATAKANA);
  expected_indices[0] = 0;
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    const commands::Preedit& preedit = output.preedit();
    EXPECT_EQ(preedit.segment_size(), 3);
    EXPECT_EQ(preedit.segment(1).value(), "ｲﾝﾎﾞ");
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, ConvertToHalfWidth) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  std::vector<int> expected_indices;
  composer_->InsertCharacterKeyAndPreedit("a", "あ");
  composer_->InsertCharacterKeyAndPreedit("b", "ｂ");
  composer_->InsertCharacterKeyAndPreedit("c", "ｃ");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("あｂｃ");
    segment->add_candidate()->value = "あべし";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  expected_indices.push_back(0);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｱbc");
  }

  // Composition will be transliterated to "ａｂｃ".
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ａｂｃ");
  }

  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "abc");
  }

  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ABC");
  }
}

TEST_F(EngineConverterTest, ConvertToHalfWidth2) {
  // http://b/2517514
  // ConvertToHalfWidth converts punctuations differently w/ or w/o kana.
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterKeyAndPreedit("q", "ｑ");
  composer_->InsertCharacterKeyAndPreedit(",", "、");
  composer_->InsertCharacterKeyAndPreedit(".", "。");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("ｑ、。");
    segment->add_candidate()->value = "q,.";
    segment->add_candidate()->value = "q､｡";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  std::vector<int> expected_indices;
  expected_indices.push_back(0);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "q､｡");
  }
}

TEST_F(EngineConverterTest, SwitchKanaTypeFromCompositionMode) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterKeyAndPreedit("a", "あ");
  composer_->InsertCharacterKeyAndPreedit("b", "ｂ");
  composer_->InsertCharacterKeyAndPreedit("c", "ｃ");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("あｂｃ");
    segment->add_candidate()->value = "あべし";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  std::vector<int> expected_indices = {0};
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "アｂｃ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｱbc");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "あｂｃ");
  }
}

TEST_F(EngineConverterTest, SwitchKanaTypeFromConversionMode) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->EditErase();
  composer_->InsertCharacterKeyAndPreedit("ka", "か");
  composer_->InsertCharacterKeyAndPreedit("n", "ん");
  composer_->InsertCharacterKeyAndPreedit("ji", "じ");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("かんじ");
    segment->add_candidate()->value = "漢字";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices = {0};
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "漢字");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "かんじ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "カンジ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｶﾝｼﾞ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "かんじ");
  }
}

TEST_F(EngineConverterTest, ResizeSegmentsFailedInSwitchKanaType) {
  const auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // ResizeSegments() is called when the conversion result has multiple
  // segments. Let the underlying converter return the result with two segments.
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "かな", "カナ");
  AddSegmentWithSingleCandidate(&segments, "たいぷ", "タイプ");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  // Suppose that ResizeSegments() fails for "かな|たいぷ" (UTF8-length is 5).
  static constexpr std::array<const uint8_t, 1> new_sizes_array = {5};
  static constexpr absl::Span<const uint8_t> new_sizes = new_sizes_array;
  EXPECT_CALL(*mock_converter, ResizeSegments(_, _, 0, new_sizes))
      .WillOnce(Return(false));

  // FocusSegmentValue() is called in the last step.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 0))
      .WillOnce(Return(true));

  // Calling SwitchKanaType() with the above set up doesn't crash.
  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
}

TEST_F(EngineConverterTest, CommitFirstSegment) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacterPreedit("かまぼこ");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";

  composer_->InsertCharacterPreedit(kKamabokono + kInbou);
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  std::vector<int> expected_indices = {0, 0};
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);
    EXPECT_EQ(conversion.segment(1).value(), "陰謀");
  }

  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices[0] += 1;
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), "カマボコの");
    EXPECT_EQ(conversion.segment(1).value(), "陰謀");
  }

  {  // Initialization of CommitSegments.
    Segments segments_after_submit;
    Segment* segment = segments_after_submit.add_segment();
    segment->set_key("いんぼう");
    segment->add_candidate()->value = "陰謀";
    segment->add_candidate()->value = "印房";
    EXPECT_CALL(*mock_converter, CommitSegments(_, _))
        .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  }
  size_t size;
  converter.CommitFirstSegment(*composer_, Context::default_instance(), &size);
  expected_indices.erase(expected_indices.begin(),
                         expected_indices.begin() + 1);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(size, Util::CharsLen(kKamabokono));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
}

// Mozc Zen: committed spans as "reading:surface" (a "*" after the chosen
// ones), shown spans as "reading:surface" with "/" before the characters
// written by the model, if any are.
std::string CommittedText(const CommitRecord& record) {
  std::string out;
  for (const CommitRecord::Committed& c : record.committed) {
    if (!out.empty()) out += "|";
    out += c.reading + ":" + c.surface + (c.chosen ? "*" : "");
  }
  return out;
}

std::string ShownText(const CommitRecord& record) {
  std::string out;
  for (const CommitRecord::Shown& s : record.shown) {
    if (!out.empty()) out += "|";
    out += s.reading + ":" + s.surface;
    if (!s.writer.empty()) {
      out += "/";
      for (const live::Writer w : s.writer) {
        out += w == live::Writer::kModel ? "1" : "0";
      }
    }
  }
  return out;
}

// What the conversion showed first (zenz's, where it marked it) is handed
// with the commit to the supplemental model's learning
// (zenz_learning.md §2), before Mozc's learning.
TEST_F(EngineConverterTest, ACommitIsHandedToTheLearning) {
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  // zenz's conversion, but for the last character of 陰謀.
  segments.mutable_conversion_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::SUPPLEMENTAL_MODEL;
  converter::Candidate* inbou =
      segments.mutable_conversion_segment(1)->mutable_candidate(0);
  inbou->attributes |= converter::Attribute::SUPPLEMENTAL_MODEL;
  inbou->model_unwritten = {false, true};
  // What was committed before.
  Segment* history = segments.push_front_segment();
  history->set_segment_type(Segment::HISTORY);
  history->set_key("きょうは");
  history->add_candidate()->value = "今日は";
  composer_->InsertCharacterPreedit("かまぼこのいんぼう");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));

  converter.SegmentFocusRight();
  converter.CandidateNext(*composer_);
  CommitRecord record;
  {
    ::testing::InSequence sequence;
    EXPECT_CALL(model, Learn(_, _)).WillOnce(SaveArg<1>(&record));
    EXPECT_CALL(*mock_converter, FinishConversion(_, _));
  }
  Context context;
  context.set_preceding_text("今日は");
  converter.Commit(*composer_, context);
  EXPECT_EQ(record.source, CommitRecord::Source::kSpace);
  EXPECT_EQ(ShownText(record), "かまぼこの:かまぼこの/11111|いんぼう:陰謀/10");
  EXPECT_EQ(record.shown_offset, 0);
  EXPECT_EQ(CommittedText(record), "かまぼこの:かまぼこの*|いんぼう:印房*");
  EXPECT_EQ(record.following, "");
  EXPECT_EQ(record.history, std::vector<std::string>({"今日は"}));
  EXPECT_EQ(record.preceding_text, "今日は");
}

// A prediction chosen with Tab and committed is an explicit act: its reading
// (the candidate's key) and surface are handed to the model's learning for
// the comparison with its own conversion (prediction_history.md §2.9). A
// conversion by Space is not.
TEST_F(EngineConverterTest, APredictionChosenWithTabIsHandedToTheLearning) {
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  {
    Segment* segment = segments.add_segment();
    segment->set_key("あず");
    converter::Candidate* c = segment->add_candidate();
    c->key = "あずにゃんぺろぺろ";
    c->content_key = "あずにゃんぺろぺろ";
    c->value = "アズにゃんぺろぺろ";
  }
  composer_->InsertCharacterPreedit("あず");
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
  ASSERT_TRUE(converter.Predict(*composer_));
  EXPECT_CALL(model, Learn(_, _)).Times(0);
  EXPECT_CALL(model, LearnPrediction(_, "あずにゃんぺろぺろ",
                                     "アズにゃんぺろぺろ"));
  converter.Commit(*composer_, Context::default_instance());
}

TEST_F(EngineConverterTest, AConversionIsNotAPredictionChosen) {
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacterPreedit("かまぼこのいんぼう");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  EXPECT_CALL(model, LearnPrediction(_, _, _)).Times(0);
  converter.Commit(*composer_, Context::default_instance());
}

TEST_F(EngineConverterTest, AFirstSegmentCommittedIsHandedToTheLearning) {
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacterPreedit("かまぼこのいんぼう");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.CandidateNext(*composer_);

  // The first segment, then the rest.
  CommitRecord first, rest;
  EXPECT_CALL(model, Learn(_, _))
      .WillOnce(SaveArg<1>(&first))
      .WillOnce(SaveArg<1>(&rest));
  Segments submitted = segments;
  Segment* kamabokono = submitted.mutable_conversion_segment(0);
  kamabokono->move_candidate(1, 0);
  kamabokono->set_segment_type(Segment::SUBMITTED);
  EXPECT_CALL(*mock_converter, CommitSegments(_, _))
      .WillOnce(DoAll(SetArgPointee<0>(submitted), Return(true)));
  size_t size = 0;
  converter.CommitFirstSegment(*composer_, Context::default_instance(), &size);
  // Not the model's (no mark): its spans shown, none of it the model's.
  EXPECT_EQ(ShownText(first), "かまぼこの:かまぼこの|いんぼう:陰謀");
  EXPECT_EQ(CommittedText(first), "かまぼこの:カマボコの*");
  EXPECT_EQ(first.following, "いんぼう");
  EXPECT_TRUE(first.history.empty());

  converter.Commit(*composer_, Context::default_instance());
  EXPECT_EQ(ShownText(rest), "かまぼこの:かまぼこの|いんぼう:陰謀");
  EXPECT_EQ(rest.shown_offset, 5);
  EXPECT_EQ(CommittedText(rest), "いんぼう:陰謀*");
  EXPECT_EQ(rest.history, std::vector<std::string>({"カマボコの"}));
}

TEST_F(EngineConverterTest, NothingHandedWithoutAConversion) {
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  EXPECT_CALL(model, Learn(_, _)).Times(0);
  // A reading committed as it is.
  composer_->InsertCharacterPreedit("かまぼこ");
  converter.CommitPreedit(*composer_, Context::default_instance());
}

// Mozc Zen (voice_segments.md §5 ④): without a supplemental model, the
// live editor's display converts around what is shown as it is (a voice
// block), each piece with what comes before it as the context.
TEST_F(EngineConverterTest, LiveDisplayAroundFixedParts) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  std::vector<std::pair<std::string, std::string>> asked;  // left, key
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly([&](const ConversionRequest& request,
                          Segments* segments) {
        asked.emplace_back(request.context().preceding_text(), request.key());
        segments->Clear();
        Segment* segment = segments->add_segment();
        segment->set_key(request.key());
        converter::Candidate* candidate = segment->add_candidate();
        candidate->key = request.key();
        candidate->value = request.key() == "わたしの" ? "私の" : "中野です";
        return true;
      });
  live::ConversionProvider* provider = converter.GetLiveProvider();
  const std::optional<std::vector<live::Span>> spans = provider->Display(
      "前", "わたしのなまえはなかのです", {{4, "なまえは", "ナマエは"}});
  ASSERT_TRUE(spans.has_value());
  std::string shown;
  for (const live::Span& span : *spans) {
    if (!shown.empty()) shown += "|";
    shown += span.reading + ":" + span.display;
  }
  EXPECT_EQ(shown, "わたしの:私の|なまえは:ナマエは|なかのです:中野です");
  EXPECT_EQ(asked, (std::vector<std::pair<std::string, std::string>>{
                       {"前", "わたしの"}, {"前私のナマエは", "なかのです"}}));
}

// The live editor's reading is the composer's preedit (digits and letters
// may be full width); the conversion is asked with the query form, as the
// typing-time display is, and the spans keep the preedit's characters.
TEST_F(EngineConverterTest, LiveDisplayAsksWithTheQueryFormOfTheReading) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  std::vector<std::string> asked;
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly([&](const ConversionRequest& request,
                          Segments* segments) {
        asked.emplace_back(request.key());
        segments->Clear();
        Segment* segment = segments->add_segment();
        segment->set_key(request.key());
        converter::Candidate* candidate = segment->add_candidate();
        candidate->key = request.key();
        candidate->value = request.key();
        return true;
      });
  live::ConversionProvider* provider = converter.GetLiveProvider();
  const std::optional<std::vector<live::Span>> spans =
      provider->Display("", "２０２６ねん３がつ", {});
  ASSERT_TRUE(spans.has_value());
  EXPECT_EQ(asked, std::vector<std::string>({"2026ねん3がつ"}));
  std::string reading;
  for (const live::Span& span : *spans) reading += span.reading;
  EXPECT_EQ(reading, "２０２６ねん３がつ");
}

// The live editor's blocks are committed as a conversion: Mozc learns them
// (FinishConversion) after zenz's learning takes the record, and they are
// the history of what follows.
TEST_F(EngineConverterTest, CommitLiveBlocks) {
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  CommitRecord record;
  record.source = CommitRecord::Source::kLiveEditor;
  record.shown = {{"きかいを", "機会を",
                   std::vector<live::Writer>(3, live::Writer::kModel)}};
  record.committed = {{"きかい", "機械", true}};
  record.following = "を";
  CommitRecord learned;
  Segments finished;
  {
    ::testing::InSequence sequence;
    EXPECT_CALL(model, Learn(_, _)).WillOnce(SaveArg<1>(&learned));
    EXPECT_CALL(*mock_converter, FinishConversion(_, _))
        .WillOnce(SaveArgPointee<1>(&finished));
  }
  composer_->InsertCharacterPreedit("きかいを");
  Context context;
  context.set_preceding_text("工場の");
  converter.CommitLiveBlocks(*composer_, context, record);
  EXPECT_EQ(learned.source, CommitRecord::Source::kLiveEditor);
  EXPECT_EQ(CommittedText(learned), "きかい:機械*");
  EXPECT_EQ(learned.preceding_text, "工場の");
  ASSERT_EQ(finished.conversion_segments_size(), 1);
  const Segment& segment = finished.conversion_segment(0);
  EXPECT_EQ(segment.key(), "きかい");
  EXPECT_EQ(segment.segment_type(), Segment::FIXED_VALUE);
  ASSERT_EQ(segment.candidates_size(), 1);
  EXPECT_EQ(segment.candidate(0).value, "機械");
  // Still composing.
  EXPECT_EQ(GetState(converter), EngineConverterInterface::COMPOSITION);
}

// Mozc Zen (zenz_learning.md §0): a commit under live conversion with the
// supplemental model asks Mozc's history to record prediction-only (what the
// user commits feeds Tab, never conversion). With live conversion off, or
// without a usable model (the history is the only learner then), the commit
// is asked as before.
class HistoryRecordingOptionTest : public EngineConverterTest {
 protected:
  // Whether the request the commit's FinishConversion got asked for
  // prediction-only recording.
  bool CommitAsked(bool live, bool model_loaded) {
    request_->set_enable_live_conversion(live);
    auto mock_converter = std::make_shared<MockConverter>();
    engine::MockSupplementalModel model;
    if (model_loaded) {
      ON_CALL(*mock_converter, GetLoadedSupplementalModel())
          .WillByDefault(Return(&model));
    }
    EngineConverter converter(mock_converter, request_, config_);
    CommitRecord record;
    record.source = CommitRecord::Source::kLiveEditor;
    record.shown = {{"きかいを", "機会を",
                     std::vector<live::Writer>(3, live::Writer::kModel)}};
    record.committed = {{"きかい", "機械", true}};
    record.following = "を";
    bool asked = false;
    EXPECT_CALL(*mock_converter, FinishConversion(_, _))
        .WillOnce(Invoke([&](const ConversionRequest& request, Segments*) {
          asked = request.options().history_prediction_only;
        }));
    composer_->InsertCharacterPreedit("きかいを");
    converter.CommitLiveBlocks(*composer_, Context::default_instance(),
                               record);
    return asked;
  }
};

TEST_F(HistoryRecordingOptionTest,
       LiveConversionWithTheModelRecordsPredictionOnly) {
  EXPECT_TRUE(CommitAsked(/*live=*/true, /*model_loaded=*/true));
}

TEST_F(HistoryRecordingOptionTest, WithoutLiveConversionTheHistoryRecordsAsBefore) {
  EXPECT_FALSE(CommitAsked(/*live=*/false, /*model_loaded=*/true));
}

TEST_F(HistoryRecordingOptionTest, WithoutTheModelTheHistoryRecordsAsBefore) {
  EXPECT_FALSE(CommitAsked(/*live=*/true, /*model_loaded=*/false));
}

TEST_F(EngineConverterTest, CommitHeadToFocusedSegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  const std::string kIberiko = "いべりこ";
  const std::string kNekowo = "ねこを";
  const std::string kItadaita = "いただいた";
  {  // Three segments as the result of conversion.
    Segments segments;
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments.add_segment();
    segment->set_key(kIberiko);
    candidate = segment->add_candidate();
    candidate->value = "イベリコ";

    segment = segments.add_segment();
    segment->set_key(kNekowo);
    candidate = segment->add_candidate();
    candidate->value = "猫を";

    segment = segments.add_segment();
    segment->set_key(kItadaita);
    candidate = segment->add_candidate();
    candidate->value = "頂いた";

    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  composer_->InsertCharacterPreedit(kIberiko + kNekowo + kItadaita);
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  // Here [イベリコ]|猫を|頂いた

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  // Here イベリコ|[猫を]|頂いた

  {  // Initialization of CommitSegments.
    Segments segments;
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments.add_segment();
    segment->set_key(kItadaita);
    candidate = segment->add_candidate();
    candidate->value = "頂いた";
    EXPECT_CALL(*mock_converter, CommitSegments(_, _))
        .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  }
  size_t size;
  converter.CommitHeadToFocusedSegments(*composer_, Context::default_instance(),
                                        &size);
  // Here 頂いた
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(size, Util::CharsLen(kIberiko + kNekowo));
  EXPECT_TRUE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitHeadToFocusedSegmentsAtLastSegment) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  SetKamaboko(&segments);
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";

  composer_->InsertCharacterPreedit(kKamabokono + kInbou);
  EXPECT_TRUE(converter.Convert(*composer_));
  // Here [かまぼこの]|陰謀

  converter.SegmentFocusRight();
  // Here かまぼこの|[陰謀]

  size_t size;
  // All the segments should be committed.
  converter.CommitHeadToFocusedSegments(*composer_, Context::default_instance(),
                                        &size);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(size, 0);
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitConvertedBracketPairText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  const std::string kKakko = "かっこ";

  {  // Initialize segments.
    segments.Clear();
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kKakko);
    candidate = segment->add_candidate();
    candidate->value = "（）";
    candidate->key = kKakko;
    candidate->content_key = kKakko;
    candidate = segment->add_candidate();
    candidate->value = "「」";
    candidate->key = kKakko;
    candidate->content_key = kKakko;
  }

  composer_->InsertCharacterPreedit(kKakko);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& preedit = output.preedit();
    EXPECT_EQ(preedit.segment_size(), 1);
    EXPECT_EQ(preedit.segment(0).value(), kKakko);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), "（）");
    EXPECT_FALSE(candidate_window.has_focused_index());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  // FinishConversion is expected to return empty Segments.
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(Segments()));

  size_t committed_key_size = 0;
  converter.CommitSuggestionByIndex(1, *composer_, Context::default_instance(),
                                    &committed_key_size);
  expected_indices.clear();
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(committed_key_size, EngineConverter::kConsumedAllCharacters);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "「」");
    EXPECT_EQ(result.key(), kKakko);
    EXPECT_EQ(result.cursor_offset(), -1);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::COMPOSITION);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitPreedit) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  std::vector<int> expected_indices;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  converter.CommitPreedit(*composer_, Context::default_instance());
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), kChars_Aiueo);
    EXPECT_EQ(result.key(), kChars_Aiueo);

    EXPECT_EQ(result.tokens_size(), 1);
    EXPECT_EQ(result.tokens(0).key(), kChars_Aiueo);
    EXPECT_EQ(result.tokens(0).value(), kChars_Aiueo);
    EXPECT_EQ(result.tokens(0).lid(), -1);
    EXPECT_EQ(result.tokens(0).rid(), -1);
  }
  EXPECT_FALSE(converter.IsActive());
}

// A reading committed for the peek is not learned (an incognito request);
// one committed otherwise is.
TEST_F(EngineConverterTest, CommitReadingWithoutLearning) {
  for (const bool learn : {true, false}) {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, FinishConversion(_, _))
        .WillOnce([learn](const ConversionRequest& request, Segments*) {
          EXPECT_EQ(request.incognito_mode(), !learn);
        });
    composer_->InsertCharacterPreedit(kChars_Aiueo);
    converter.CommitReading(*composer_, Context::default_instance(), learn);
    composer_->Reset();
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_EQ(output.result().value(), kChars_Aiueo);
  }
}

TEST_F(EngineConverterTest, CommitPreeditBracketPairText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  std::vector<int> expected_indices;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  composer_->InsertCharacterPreedit("（）");
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  converter.CommitPreedit(*composer_, Context::default_instance());
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "（）");
    EXPECT_EQ(result.key(), "（）");
    EXPECT_EQ(result.cursor_offset(), -1);
  }

  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, ClearSegmentsBeforeSuggest) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Call Suggest() and sets the segments of converter to the following one.
  const Segments& segments = GetSegmentsTest();
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("てすと");
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);

  // Then, call Suggest() again. It should be called with brand new segments.
  Segments empty;
  EXPECT_CALL(*mock_converter,
              StartPrediction(_, Pointee(EqualsSegments(empty))))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
}

TEST_F(EngineConverterTest, PredictIsNotCalledInPredictionState) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Call Predict() and sets the segments of converter to the following one. By
  // calling Predict(), converter enters PREDICTION state.
  const Segments& segments = GetSegmentsTest();
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
  composer_->InsertCharacterPreedit("てすと");
  EXPECT_TRUE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);

  // Then, call Predict() again. PredictForRequest() is not called.
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .Times(0);
  EXPECT_CALL(*mock_converter, PrependCandidates(_, _, _))
      .WillOnce(SetArgPointee<2>(segments));
  EXPECT_TRUE(converter.Predict(*composer_));
}

// Mozc Zen (prediction_history.md §2.3): a suggestion the model wrote as a
// whole, taken as it is, is committed as shown (it is observed for
// prediction, not learned); one that is not, or not wholly, is the user's
// choice.
TEST_F(EngineConverterTest, ASuggestionWrittenByTheModelIsCommittedAsShown) {
  struct Case {
    uint32_t attributes;
    std::vector<bool> unwritten;
    bool as_shown;
  };
  for (const Case& c :
       {Case{converter::Attribute::SUPPLEMENTAL_MODEL, {}, true},
        Case{converter::Attribute::SUPPLEMENTAL_MODEL, {false, true}, false},
        Case{0, {}, false}}) {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    {
      Segment* segment = segments.add_segment();
      segment->set_key(kChars_Mo);
      converter::Candidate* candidate = segment->add_candidate();
      candidate->value = kChars_Mozukusu;
      candidate->key = kChars_Mozukusu;
      candidate->content_key = kChars_Mozukusu;
      candidate->attributes = c.attributes;
      candidate->model_unwritten = c.unwritten;
    }
    composer_->Reset();
    composer_->InsertCharacterPreedit(kChars_Mo);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));

    EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
        .WillOnce(Return(true));
    bool as_shown = false;
    EXPECT_CALL(*mock_converter, FinishConversion(_, _))
        .WillOnce([&](const ConversionRequest& request, Segments* segments) {
          as_shown = request.IsModelOutputAsShown(kChars_Mozukusu,
                                                  kChars_Mozukusu);
          *segments = Segments();
        });
    size_t committed_key_size = 0;
    converter.CommitSuggestionByIndex(0, *composer_,
                                      Context::default_instance(),
                                      &committed_key_size);
    EXPECT_EQ(as_shown, c.as_shown)
        << "attributes=" << c.attributes
        << " unwritten=" << c.unwritten.size();
  }
}

TEST_F(EngineConverterTest, CommitSuggestionByIndex) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->key = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->key = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& preedit = output.preedit();
    EXPECT_EQ(preedit.segment_size(), 1);
    EXPECT_EQ(preedit.segment(0).value(), kChars_Mo);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_FALSE(candidate_window.has_focused_index());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  // FinishConversion is expected to return empty Segments.
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(Segments()));

  size_t committed_key_size = 0;
  converter.CommitSuggestionByIndex(1, *composer_, Context::default_instance(),
                                    &committed_key_size);
  expected_indices.clear();
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(committed_key_size, EngineConverter::kConsumedAllCharacters);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), kChars_Momonga);
    EXPECT_EQ(result.key(), kChars_Momonga);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::COMPOSITION);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, CommitSuggestionById) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->key = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->key = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);

  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // FinishConversion is expected to return empty Segments.
  constexpr int kCandidateIndex = 1;
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(Segments()));
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, kCandidateIndex))
      .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  size_t committed_key_size = 0;
  converter.CommitSuggestionById(kCandidateIndex, *composer_,
                                 Context::default_instance(),
                                 &committed_key_size);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices.clear();
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(committed_key_size, EngineConverter::kConsumedAllCharacters);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), kChars_Momonga);
    EXPECT_EQ(result.key(), kChars_Momonga);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::COMPOSITION);
  }
}

TEST_F(EngineConverterTest, PartialPrediction) {
  request_test_util::FillMobileRequest(request_.get());
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments1, segments2;
  Segments suggestion_segments;
  const std::string kChars_Kokode = "ここで";
  const std::string kChars_Hakimonowo = "はきものを";

  {  // Initialize mock segments for partial prediction
    Segment* segment = segments1.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Kokode);
    candidate = segment->add_candidate();
    candidate->value = "此処では";
    candidate->key = kChars_Kokode;
    candidate->content_key = kChars_Kokode;
    candidate->attributes = converter::Attribute::PARTIALLY_KEY_CONSUMED;
    candidate->consumed_key_size = Util::CharsLen(kChars_Kokode);
  }

  // Suggestion that matches to the same key by its prefix.
  // Should not be used by partial prediction.
  {
    Segment* segment = suggestion_segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Kokode);
    candidate = segment->add_candidate();
    candidate->value = "ここでは着物を";
    candidate->key = "ここではきものを";
    candidate->content_key = candidate->key;
    candidate = segment->add_candidate();
  }

  {  // Initialize mock segments for prediction
    Segment* segment = segments2.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Hakimonowo);
    candidate = segment->add_candidate();
    candidate->value = "此処では";
    candidate->key = kChars_Hakimonowo;
    candidate->content_key = kChars_Hakimonowo;
  }

  // "ここではきものを|"    ("|" is cursor position)
  composer_->InsertCharacterPreedit(kChars_Kokode + kChars_Hakimonowo);
  composer_->MoveCursorToEnd();
  // Prediction for "ここではきものを".
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(suggestion_segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // "|ここではきものを"    ("|" is cursor position)
  composer_->MoveCursorTo(0);

  // Prediction for "ここではきものを".
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(suggestion_segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // "ここで|はきものを"    ("|" is cursor position)
  composer_->MoveCursorTo(3);

  // Partial prediction for "ここで"
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments1), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // commit partial suggestion
  size_t committed_key_size = 0;
  EXPECT_CALL(*mock_converter,
              CommitPartialSuggestionSegmentValue(_, _, _, _, _))
      .WillOnce(DoAll(SetArgPointee<0>(segments2), Return(true)));
  converter.CommitSuggestionById(0, *composer_, Context::default_instance(),
                                 &committed_key_size);
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_EQ(committed_key_size, Util::CharsLen(kChars_Kokode));
  // Indices should be {0} since there is another segment.
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "此処では");
    EXPECT_EQ(result.key(), kChars_Kokode);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::SUGGESTION);
  }
}

// The user history's candidates have their keys as the preedit is ("？"), the
// prediction query has "?": a candidate with the key of the other width is the
// one live conversion shows, not the reading.
TEST_F(EngineConverterTest, LiveConversionShowsCandidateOfFullWidthKey) {
  request_->set_enable_live_conversion(true);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key("めにゅーから?");
  converter::Candidate* candidate = segment->add_candidate();
  candidate->key = "めにゅーから？";
  candidate->content_key = candidate->key;
  candidate->value = "メニューカラ？";
  candidate = segment->add_candidate();
  candidate->key = "めにゅーから?";
  candidate->content_key = candidate->key;
  candidate->value = "メニューから?";
  composer_->InsertCharacterPreedit("めにゅーから？");
  ASSERT_EQ(composer_->GetQueryForPrediction(), "めにゅーから?");
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_EQ(output.preedit().segment_size(), 1);
  EXPECT_EQ(output.preedit().segment(0).value(), "メニューカラ？");
}

// Mozc Zen (zenz_learning.md §0): with live conversion and the supplemental
// model, what Space lists (PredictForLiveConversion) is asked without the
// user history's results; what is typed (Suggest) and Tab's prediction
// (Predict) have them (LiveDisplayOptionTest below), live conversion off, and
// live conversion without a usable model are asked as before.
class UserHistoryOptionTest : public EngineConverterTest {
 protected:
  static Segments OneSegment() {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("あずにゃん");
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = "あずにゃん";
    candidate->content_key = candidate->key;
    candidate->value = "あずにゃん";
    return segments;
  }

  enum class Action { kSuggest, kSpace, kTab };

  // Whether the option was set in the request the action's prediction was
  // asked with (a converter of its own for each).
  bool Asked(bool live, bool model_loaded, Action action) {
    request_->set_enable_live_conversion(live);
    auto mock_converter = std::make_shared<MockConverter>();
    engine::MockSupplementalModel model;
    if (model_loaded) {
      ON_CALL(*mock_converter, GetLoadedSupplementalModel())
          .WillByDefault(Return(&model));
    }
    EngineConverter converter(mock_converter, request_, config_);
    std::vector<bool> asked;
    const Segments segments = OneSegment();
    auto answer = [&](const ConversionRequest& request, Segments* out) {
      asked.push_back(request.options().exclude_user_history_results);
      *out = segments;
      return true;
    };
    auto answer_with_previous = [&](const ConversionRequest& request,
                                    const Segment&, Segments* out) {
      return answer(request, out);
    };
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillRepeatedly(Invoke(answer));
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillRepeatedly(Invoke(answer_with_previous));
    composer_->InsertCharacterPreedit("あずにゃん");
    switch (action) {
      case Action::kSuggest:
        EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
        break;
      case Action::kSpace:
        EXPECT_TRUE(converter.PredictForLiveConversion(
            *composer_, Context::default_instance()));
        break;
      case Action::kTab:
        EXPECT_TRUE(converter.Predict(*composer_));
        break;
    }
    EXPECT_FALSE(asked.empty());
    return !asked.empty() && asked.back();
  }

  std::vector<bool> AskedAll(bool live, bool model_loaded) {
    std::vector<bool> all;
    for (const Action action :
         {Action::kSuggest, Action::kSpace, Action::kTab}) {
      SetUp();
      all.push_back(Asked(live, model_loaded, action));
    }
    return all;
  }
};

// Only Space's list leaves the history out.
TEST_F(UserHistoryOptionTest, LiveConversionWithTheModelSpaceAsksWithoutIt) {
  EXPECT_EQ(AskedAll(/*live=*/true, /*model_loaded=*/true),
            std::vector<bool>({false, true, false}));
}

TEST_F(UserHistoryOptionTest, WithoutLiveConversionTheHistoryStays) {
  EXPECT_EQ(AskedAll(/*live=*/false, /*model_loaded=*/true),
            std::vector<bool>({false, false, false}));
}

// The history is the only learner then: classic behaviour (the user may
// overrule this).
TEST_F(UserHistoryOptionTest, WithoutTheModelTheHistoryStays) {
  EXPECT_EQ(AskedAll(/*live=*/true, /*model_loaded=*/false),
            std::vector<bool>({false, false, false}));
}

// Mozc Zen (zenz_learning.md §0), as asked: with live conversion and the
// model, what is typed and Tab ask with the user history, for the first
// result that is not from it (live_display_first); Tab goes on from the
// suggestions shown while typing (one list), it does not ask again; Space
// leaves the history out.
class LiveDisplayOptionTest : public UserHistoryOptionTest {
 protected:
  struct Ask {
    bool exclude;
    bool display_first;
    bool operator==(const Ask& other) const {
      return exclude == other.exclude && display_first == other.display_first;
    }
  };

  // The options of each prediction the actions ask for, on one converter.
  std::vector<Ask> Asks(bool live, bool model_loaded,
                        const std::vector<Action>& actions) {
    request_->set_enable_live_conversion(live);
    auto mock_converter = std::make_shared<MockConverter>();
    engine::MockSupplementalModel model;
    if (model_loaded) {
      ON_CALL(*mock_converter, GetLoadedSupplementalModel())
          .WillByDefault(Return(&model));
    }
    EngineConverter converter(mock_converter, request_, config_);
    std::vector<Ask> asked;
    const Segments segments = OneSegment();
    auto answer = [&](const ConversionRequest& request, Segments* out) {
      asked.push_back({request.options().exclude_user_history_results,
                       request.options().live_display_first});
      *out = segments;
      return true;
    };
    auto answer_with_previous = [&](const ConversionRequest& request,
                                    const Segment&, Segments* out) {
      return answer(request, out);
    };
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillRepeatedly(Invoke(answer));
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillRepeatedly(Invoke(answer_with_previous));
    composer_->InsertCharacterPreedit("あずにゃん");
    for (const Action action : actions) {
      switch (action) {
        case Action::kSuggest:
          EXPECT_TRUE(
              converter.Suggest(*composer_, Context::default_instance()));
          break;
        case Action::kSpace:
          EXPECT_TRUE(converter.PredictForLiveConversion(
              *composer_, Context::default_instance()));
          break;
        default:
          EXPECT_TRUE(converter.Predict(*composer_));
          break;
      }
    }
    return asked;
  }
};

TEST_F(LiveDisplayOptionTest,
       TheKeystrokeAsksWithTheHistoryAndTheDisplayFirst) {
  EXPECT_EQ(Asks(true, true, {Action::kSuggest}),
            std::vector<Ask>({{false, true}}));
}

// Tab after the suggestions: their list, asked for nothing again.
TEST_F(LiveDisplayOptionTest, TabGoesOnFromTheSuggestions) {
  EXPECT_EQ(Asks(true, true, {Action::kSuggest, Action::kTab}),
            std::vector<Ask>({{false, true}}));
}

// Tab without suggestions to go on from.
TEST_F(LiveDisplayOptionTest,
       TabAloneAsksWithTheHistoryAndTheDisplayFirst) {
  EXPECT_EQ(Asks(true, true, {Action::kTab}),
            std::vector<Ask>({{false, true}}));
}

// Space's list stays as it was made: without the history's results.
TEST_F(LiveDisplayOptionTest, SpaceStaysWithoutTheHistory) {
  const std::vector<Ask> asked = Asks(true, true, {Action::kSpace});
  ASSERT_FALSE(asked.empty());
  EXPECT_TRUE(asked.back().exclude);
}

TEST_F(LiveDisplayOptionTest, WithoutLiveConversionNothingChanges) {
  EXPECT_EQ(Asks(false, true, {Action::kSuggest, Action::kTab}),
            std::vector<Ask>({{false, false}}));
}

TEST_F(LiveDisplayOptionTest, WithoutTheModelNothingChanges) {
  EXPECT_EQ(Asks(true, false, {Action::kSuggest, Action::kTab}),
            std::vector<Ask>({{false, false}}));
}

// The list while typing and Space's list (candidate_lists.md): with live
// conversion and the model, one list.
class CandidateListsTest : public EngineConverterTest {
 protected:
  static constexpr absl::string_view kReading = "こうえん";

  // A prediction's segment: (key, value) pairs.
  static Segments Predicted(
      const std::vector<std::pair<std::string, std::string>>& candidates) {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key(kReading);
    for (const auto& [key, value] : candidates) {
      converter::Candidate* candidate = segment->add_candidate();
      candidate->key = key;
      candidate->content_key = key;
      candidate->value = value;
      candidate->content_value = value;
    }
    return segments;
  }

  // The candidate selected (as the preedit shows it).
  std::string Selected(EngineConverter& converter) {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    std::string value;
    for (const commands::Preedit::Segment& segment :
         output.preedit().segment()) {
      value += segment.value();
    }
    return value;
  }

  static std::vector<std::string> Values(const EngineConverter& converter) {
    std::vector<std::string> values;
    const Segment& segment = GetSegments(converter).conversion_segment(0);
    for (size_t i = 0; i < segment.candidates_size(); ++i) {
      values.push_back(segment.candidate(i).value);
    }
    return values;
  }

  // What Mozc's suggestion gives while typing こうえん, the first being
  // what is shown.
  static Segments WhileTyping() {
    return Predicted({{"こうえん", "公園"},
                      {"こうえんにいく", "公園に行く"},
                      {"こうえん", "講演"},
                      {"こうえん", "こうえん"},
                      {"こうえん", "コウエン"},
                      {"こうえん", "KOUEN"},
                      {"こうえんかい", "講演会"},
                      {"こうえん", "後援"}});
  }

  // The list Suggest leaves, with live conversion and the model or not.
  std::vector<std::string> Suggested(bool live, bool model_loaded) {
    request_->set_enable_live_conversion(live);
    auto mock_converter = std::make_shared<MockConverter>();
    engine::MockSupplementalModel model;
    if (model_loaded) {
      ON_CALL(*mock_converter, GetLoadedSupplementalModel())
          .WillByDefault(Return(&model));
    }
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(WhileTyping()), Return(true)));
    composer_->InsertCharacterPreedit(kReading);
    EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
    return Values(converter);
  }
};

// What is shown, then Mozc's order, the longer readings among the others
// (not after them); none of the reading's writings in kana or Latin
// letters only.
TEST_F(CandidateListsTest, WhileTypingTheListIsInMozcsOrder) {
  EXPECT_EQ(Suggested(/*live=*/true, /*model_loaded=*/true),
            std::vector<std::string>(
                {"公園", "公園に行く", "講演", "講演会", "後援"}));
}

// A block's menu (live editor): Mozc's candidates for the reading as one
// segment, then the reading; no conversion by the model (the block shows
// its conversion already), which would make the user wait for it.
TEST_F(CandidateListsTest, ABlocksMenuDoesNotWaitForTheModel) {
  request_->set_enable_live_conversion(true);
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EXPECT_CALL(model, LiveConvert(_, _)).Times(0);
  EngineConverter converter(mock_converter, request_, config_);
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(Predicted({{"こうえん", "公園"},
                                                        {"こうえん", "講演"}})),
                            Return(true)));
  EXPECT_EQ(converter.Candidates("今日は", "こうえん", /*words_first=*/false),
            std::vector<std::string>({"公園", "講演", "こうえん"}));
}

// Space's list: the list while typing without the longer readings, then
// the new prediction (the supplemental model's and Mozc's), each value
// once.
TEST_F(CandidateListsTest, SpaceGoesOnFromTheListWhileTyping) {
  request_->set_enable_live_conversion(true);
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(WhileTyping()), Return(true)));
  const Segments space = Predicted({{"こうえん", "公園"},
                                    {"こうえん", "好演"},
                                    {"こうえん", "講演"},
                                    {"こうえん", "こうえん"},
                                    {"こうえん", "コウエン"}});
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillRepeatedly(DoAll(SetArgPointee<2>(space), Return(true)));
  composer_->InsertCharacterPreedit(kReading);
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  const std::vector<std::string> typing = Values(converter);
  ASSERT_TRUE(
      converter.PredictForLiveConversion(*composer_, Context::default_instance()));
  const std::vector<std::string> listed = Values(converter);
  EXPECT_EQ(listed, std::vector<std::string>({"公園", "講演", "後援", "好演",
                                              "こうえん", "コウエン"}));
  // Its start is the list while typing without the longer readings (公園に
  // 行く, 講演会), in the same order.
  std::vector<std::string> same_reading;
  for (const std::string& value : typing) {
    if (value != "公園に行く" && value != "講演会") same_reading.push_back(value);
  }
  ASSERT_EQ(same_reading.size(), 3);
  ASSERT_GE(listed.size(), 3);
  EXPECT_EQ(same_reading,
            std::vector<std::string>(listed.begin(), listed.begin() + 3));
  // The first is what was shown: Space goes on to the second.
  EXPECT_EQ(Selected(converter), "講演");
}

// Tab while typing: the list while typing, whose first is what is shown;
// one Tab goes on to the second (as Space), so that it changes the text.
TEST_F(CandidateListsTest, TabGoesOnFromWhatIsShown) {
  request_->set_enable_live_conversion(true);
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(WhileTyping()), Return(true)));
  // Tab lists what was suggested while typing (as the converter does).
  EXPECT_CALL(*mock_converter, PrependCandidates(_, _, _))
      .WillRepeatedly([](const ConversionRequest&, const Segment& segment,
                         Segments* segments) {
        segments->PrependCandidates(segment);
      });
  composer_->InsertCharacterPreedit(kReading);
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  ASSERT_TRUE(
      converter.PredictFromShown(*composer_, Context::default_instance()));
  EXPECT_EQ(Values(converter).front(), "公園");
  EXPECT_EQ(Selected(converter), "公園に行く");
}

// One writing once: the model's 講演 and Mozc's 講演 with a description
// commit the same, so the lists keep the first with the description. A
// text presentation selector (U+FE0E, the model's "↑" U+FE0E) does not make
// another writing.
TEST_F(CandidateListsTest, AWritingIsListedOnce) {
  request_->set_enable_live_conversion(true);
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  Segments typing = Predicted({{"こうえん", "公園"},
                               {"こうえん", "講演"},
                               {"こうえん", "好演"},
                               {"こうえん", "講演"},
                               {"こうえん", "↑\xEF\xB8\x8E"},
                               {"こうえん", "↑"}});
  typing.mutable_conversion_segment(0)->mutable_candidate(3)->description =
      "説明";
  typing.mutable_conversion_segment(0)->mutable_candidate(5)->description =
      "矢印(上)";
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(typing), Return(true)));
  const Segments space = Predicted({{"こうえん", "公園"},
                                    {"こうえん", "後援"},
                                    {"こうえん", "後援"}});
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillRepeatedly(DoAll(SetArgPointee<2>(space), Return(true)));
  composer_->InsertCharacterPreedit(kReading);
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_EQ(Values(converter),
            std::vector<std::string>(
                {"公園", "講演", "好演", "↑\xEF\xB8\x8E"}));
  EXPECT_EQ(GetSegments(converter).conversion_segment(0).candidate(1)
                .description,
            "説明");
  EXPECT_EQ(GetSegments(converter).conversion_segment(0).candidate(3)
                .description,
            "矢印(上)");
  ASSERT_TRUE(
      converter.PredictForLiveConversion(*composer_, Context::default_instance()));
  const std::vector<std::string> listed = Values(converter);
  for (const std::string& value : listed) {
    EXPECT_EQ(std::count(listed.begin(), listed.end(), value), 1) << value;
  }
}

// A short input shown in kana (zen_config.short_kana_chars): the list while
// typing starts with the kana, what is shown, once; Mozc's order follows.
TEST_F(CandidateListsTest, AShortInputInKanaIsFirstWhileTyping) {
  config_->mutable_zen_config()->set_short_kana_chars(4);
  const std::vector<std::string> listed =
      Suggested(/*live=*/true, /*model_loaded=*/true);
  ASSERT_GE(listed.size(), 2);
  EXPECT_EQ(listed[0], "こうえん");
  EXPECT_EQ(listed[1], "公園");
  EXPECT_EQ(std::count(listed.begin(), listed.end(), "こうえん"), 1);
  EXPECT_EQ(std::count(listed.begin(), listed.end(), "コウエン"), 0);
}

// A short input shown in kana (zen_config.short_kana_chars): the kana is
// the first of Space's list, and Space goes on to the second, the model's
// conversion (what would have been shown).
TEST_F(CandidateListsTest, SpaceGoesOnFromAShortInputInKana) {
  request_->set_enable_live_conversion(true);
  config_->mutable_zen_config()->set_short_kana_chars(4);
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(WhileTyping()), Return(true)));
  const Segments space = Predicted({{"こうえん", "好演"},
                                    {"こうえん", "公園"},
                                    {"こうえん", "こうえん"}});
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillRepeatedly(DoAll(SetArgPointee<2>(space), Return(true)));
  composer_->InsertCharacterPreedit(kReading);
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  ASSERT_EQ(converter.GetLiveCandidate(*composer_), nullptr);
  ASSERT_TRUE(
      converter.PredictForLiveConversion(*composer_, Context::default_instance()));
  const std::vector<std::string> listed = Values(converter);
  ASSERT_GE(listed.size(), 2);
  EXPECT_EQ(listed[0], "こうえん");
  EXPECT_EQ(listed[1], "好演");  // the model's conversion
  EXPECT_EQ(std::count(listed.begin(), listed.end(), "こうえん"), 1);
  EXPECT_EQ(Selected(converter), "好演");
}

// Tab on a short input shown in kana: the kana first, one Tab to the next.
TEST_F(CandidateListsTest, TabGoesOnFromAShortInputInKana) {
  request_->set_enable_live_conversion(true);
  config_->mutable_zen_config()->set_short_kana_chars(4);
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(WhileTyping()), Return(true)));
  EXPECT_CALL(*mock_converter, PrependCandidates(_, _, _))
      .WillRepeatedly([](const ConversionRequest&, const Segment& segment,
                         Segments* segments) {
        segments->PrependCandidates(segment);
      });
  composer_->InsertCharacterPreedit(kReading);
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  ASSERT_TRUE(
      converter.PredictFromShown(*composer_, Context::default_instance()));
  const std::vector<std::string> listed = Values(converter);
  EXPECT_EQ(listed.front(), "こうえん");
  EXPECT_EQ(std::count(listed.begin(), listed.end(), "こうえん"), 1);
  EXPECT_EQ(Selected(converter), "公園");
}

// Space before the model's conversion of all that is typed was shown (the
// display was an interim one, or from an older keystroke): that conversion,
// waited for, is the first candidate and selected, as the user has not seen
// it; what was shown follows it.
TEST_F(CandidateListsTest, SpaceSelectsTheModelsConversionNotShownYet) {
  request_->set_enable_live_conversion(true);
  auto mock_converter = std::make_shared<MockConverter>();
  engine::MockSupplementalModel model;
  ON_CALL(*mock_converter, GetLoadedSupplementalModel())
      .WillByDefault(Return(&model));
  EngineConverter converter(mock_converter, request_, config_);
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(WhileTyping()), Return(true)));
  // The new prediction: the model's conversion first.
  const Segments space = Predicted({{"こうえん", "好演"},
                                    {"こうえん", "公園"},
                                    {"こうえん", "講演"},
                                    {"こうえん", "こうえん"}});
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillRepeatedly(DoAll(SetArgPointee<2>(space), Return(true)));
  composer_->InsertCharacterPreedit(kReading);
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  ASSERT_TRUE(
      converter.PredictForLiveConversion(*composer_, Context::default_instance()));
  const std::vector<std::string> listed = Values(converter);
  ASSERT_GE(listed.size(), 2);
  EXPECT_EQ(listed[0], "好演");
  EXPECT_EQ(listed[1], "公園");  // what was shown
  EXPECT_EQ(Selected(converter), "好演");
}

TEST_F(CandidateListsTest, WithoutLiveConversionOrTheModelMozcsOrder) {
  std::vector<std::string> mozc;
  const Segments typing = WhileTyping();
  const Segment& segment = typing.conversion_segment(0);
  for (size_t i = 0; i < segment.candidates_size(); ++i) {
    mozc.push_back(segment.candidate(i).value);
  }
  EXPECT_EQ(Suggested(/*live=*/false, /*model_loaded=*/true), mozc);
  SetUp();
  EXPECT_EQ(Suggested(/*live=*/true, /*model_loaded=*/false), mozc);
}

TEST_F(EngineConverterTest, SuggestAndPredict) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  const Segments suggest_segments = []() {
    // Initialize mock segments for suggestion
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    return segments;
  }();
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Action 1. Suggest()
  // ["もずくす", "ももんが"] will be suggested.
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(suggest_segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));

  Mock::VerifyAndClearExpectations(&mock_converter);

  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_TRUE(output.candidate_window().has_footer());
    if constexpr (port::IsChannelDev() && port::IsGoogleOfficialBuild()) {
      EXPECT_FALSE(output.candidate_window().footer().has_label());
      EXPECT_TRUE(output.candidate_window().footer().has_sub_label());
    } else {
      EXPECT_TRUE(output.candidate_window().footer().has_label());
      EXPECT_FALSE(output.candidate_window().footer().has_sub_label());
    }
    EXPECT_FALSE(output.candidate_window().footer().index_visible());
    EXPECT_FALSE(output.candidate_window().footer().logo_visible());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_FALSE(candidate_window.has_focused_index());
  }

  // Action 2. Predict()
  // ["もずくす", "ももんが"] will be shown as prediction.
  // "もずくす" is focused.
  //
  // Since Suggest() was called, the converter stores its results internally. In
  // this case, the prediction is not triggered.
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .Times(0);
  // b/417900855: Post processing should be called for the previous segments.
  // We have different rewriter set for prediction and suggestion.
  EXPECT_CALL(*mock_converter,
              PrependCandidates(
                  _, EqualsSegment(suggest_segments.conversion_segment(0)), _))
      .WillOnce(SetArgPointee<2>(suggest_segments));
  EXPECT_TRUE(converter.Predict(*composer_));

  Mock::VerifyAndClearExpectations(&mock_converter);

  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_FALSE(output.candidate_window().footer().has_label());
    EXPECT_TRUE(output.candidate_window().footer().index_visible());
    EXPECT_TRUE(output.candidate_window().footer().logo_visible());

    // Check the conversion
    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), kChars_Mozukusu);

    // Check the candidate list
    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should be the same as suggestion
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_EQ(candidate_window.candidate(1).value(), kChars_Momonga);
    EXPECT_TRUE(candidate_window.has_focused_index());
    EXPECT_EQ(candidate_window.focused_index(), 0);
  }

  // Action 3. CandidateNext()
  // "ももんが" is focused.

  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  Mock::VerifyAndClearExpectations(&mock_converter);

  // Action 4. CandidateNext()
  // Prediction is expanded.
  // converter returns:
  // ["もずくす", "ももんが", "もずく", "ももんが", "モンドリアン"]
  // output is deduped:
  // ["もずくす", "ももんが", "もずく", "モンドリアン"]
  // "もずく" is focused.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 2))
      .WillOnce(Return(true));
  const Segments expanded_segments = []() {
    Segments segments;
    // Initialize mock segments for prediction
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    // From previous suggestion
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    // From prediction
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozuku;
    candidate->content_key = kChars_Mozuku;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    candidate = segment->add_candidate();
    candidate->value = "モンドリアン";
    candidate->content_key = "もんどりあん";
    return segments;
  }();
  EXPECT_CALL(*mock_converter,
              StartPredictionWithPreviousSuggestion(
                  _, EqualsSegment(suggest_segments.conversion_segment(0)), _))
      .WillRepeatedly(DoAll(SetArgPointee<2>(expanded_segments), Return(true)));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices[0] += 2;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {
    // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should be merged with the previous suggestions.
    EXPECT_EQ(candidate_window.size(), 4);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_EQ(candidate_window.candidate(1).value(), kChars_Momonga);
    EXPECT_EQ(candidate_window.candidate(2).value(), kChars_Mozuku);
    EXPECT_EQ(candidate_window.candidate(3).value(), "モンドリアン");
    EXPECT_TRUE(candidate_window.has_focused_index());
  }

  // Action 5. CandidateNext()
  // "モンドリアン" is focused.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 4))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices[0] += 1;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Action 6. Commit()
  // Commit "モンドリアン".
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 4))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _));
  converter.Commit(*composer_, Context::default_instance());
  Mock::VerifyAndClearExpectations(&mock_converter);
  composer_->Reset();
  expected_indices.clear();
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {  // Check the submitted value
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "モンドリアン");
    EXPECT_EQ(result.key(), "もんどりあん");
  }

  // Action 7. Predict() (Next Word Prediction)
  // After commit, the state should be reset. Thus, calling prediction before
  // suggestion should trigger StartPrediction().
  const Segment kEmptySegment;
  const Segments nwp_segments = []() {
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    candidate = segment->add_candidate();
    candidate->value = "が";
    candidate->content_key = "が";
    candidate = segment->add_candidate();
    candidate->value = "の";
    candidate->content_key = "の";
    return segments;
  }();
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(
                                   _, EqualsSegment(kEmptySegment), _))
      .WillOnce(DoAll(SetArgPointee<2>(nwp_segments), Return(true)));
  expected_indices.push_back(0);
  EXPECT_TRUE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    // Check the composition
    const commands::Preedit& composition = output.preedit();
    EXPECT_EQ(composition.segment_size(), 1);
    EXPECT_EQ(composition.segment(0).value(), "が");

    // Check the candidate list
    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should NOT be merged with the previous suggestions.
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), "が");
    EXPECT_EQ(candidate_window.candidate(1).value(), "の");
    EXPECT_TRUE(candidate_window.has_focused_index());
  }
}

TEST_F(EngineConverterTest, SuggestFillIncognitoCandidateWords) {
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // A matcher to test if the given conversion request sets incognito_mode().
  constexpr auto IsIncognitoConversionRequest = [](bool is_incognito) {
    return Property(&ConversionRequest::incognito_mode, Eq(is_incognito));
  };
  {
    request_->set_fill_incognito_candidate_words(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter,
                StartPrediction(IsIncognitoConversionRequest(false), _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_FALSE(output.has_incognito_candidate_words());
  }
  {
    request_->set_fill_incognito_candidate_words(true);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter,
                StartPrediction(IsIncognitoConversionRequest(false), _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_CALL(*mock_converter,
                StartPrediction(IsIncognitoConversionRequest(true), _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_TRUE(output.has_incognito_candidate_words());
  }
}

TEST_F(EngineConverterTest, SuggestFillIncognitoCandidateWordsEmptySegments) {
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // A matcher to test if the given conversion request sets incognito_mode().
  constexpr auto IsIncognitoConversionRequest = [](bool is_incognito) {
    return Property(&ConversionRequest::incognito_mode, Eq(is_incognito));
  };
  request_->set_fill_incognito_candidate_words(true);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Normal suggestion succeeds, but the incognito suggestion fails to produce
  // any candidates.  In this case |incognito_segments_| is left empty even
  // though the request asks to fill incognito candidate words.
  // FillOutput must not access out-of-bounds segments, and must not materialize
  // the field either, so has_incognito_candidate_words() stays false.
  EXPECT_CALL(*mock_converter,
              StartPrediction(IsIncognitoConversionRequest(false), _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_CALL(*mock_converter,
              StartPrediction(IsIncognitoConversionRequest(true), _))
      .WillOnce(Return(false));

  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_incognito_candidate_words());
}

TEST_F(EngineConverterTest, OnePhaseSuggestion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  request_->set_mixed_conversion(true);
  Segments segments;
  {  // Initialize mock segments for suggestion (internally prediction)
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozuku;
    candidate->content_key = kChars_Mozuku;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    candidate = segment->add_candidate();
    candidate->value = "モンドリアン";
    candidate->content_key = "もんどりあん";
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion (internally prediction)
  // Use "prediction" mock as this suggestion uses prediction internally.
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 3);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozuku);
    EXPECT_EQ(candidate_window.candidate(1).value(), kChars_Momonga);
    EXPECT_EQ(candidate_window.candidate(2).value(), "モンドリアン");
    EXPECT_FALSE(candidate_window.has_focused_index());
  }
}

TEST_F(EngineConverterTest, SuppressSuggestionWhenNotRequested) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _)).Times(0);
  // No candidates should be visible because we are on password field.

  ConversionPreferences conversion_preferences =
      converter.conversion_preferences();
  conversion_preferences.request_suggestion = false;
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance(),
                                 conversion_preferences));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, SuppressSuggestionOnPasswordField) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  composer_->SetInputFieldType(Context::PASSWORD);
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _)).Times(0);

  // No candidates should be visible because we are on password field.
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, AppendCandidateList) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  SetState(EngineConverterInterface::CONVERSION, &converter);
  converter.set_use_cascading_window(true);
  Segments segments;

  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());

    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::CONVERSION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    // 3 == hiragana cand, katakana cand and sub candidate list.
    EXPECT_EQ(candidate_list.size(), 3);
    EXPECT_TRUE(candidate_list.focused());
    size_t sub_cand_list_count = 0;
    for (size_t i = 0; i < candidate_list.size(); ++i) {
      if (candidate_list.candidate(i).HasSubcandidateList()) {
        ++sub_cand_list_count;
      }
    }
    // Sub candidate list for T13N.
    EXPECT_EQ(sub_cand_list_count, 1);
  }
  {
    Segment* segment = segments.mutable_conversion_segment(0);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->value = "あいうえお_2";
    // New meta candidates.
    // They should be ignored.
    std::vector<converter::Candidate>* meta_candidates =
        segment->mutable_meta_candidates();
    meta_candidates->clear();
    meta_candidates->resize(1);
    meta_candidates->at(0).value = "t13nValue";
    meta_candidates->at(0).content_value = "t13nValue";
    meta_candidates->at(0).content_key = segment->key();

    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::CONVERSION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    // 4 == hiragana cand, katakana cand, hiragana cand2
    // and sub candidate list.
    EXPECT_EQ(candidate_list.size(), 4);
    EXPECT_TRUE(candidate_list.focused());
    size_t sub_cand_list_count = 0;
    std::set<int> id_set;
    for (size_t i = 0; i < candidate_list.size(); ++i) {
      if (candidate_list.candidate(i).HasSubcandidateList()) {
        ++sub_cand_list_count;
      } else {
        // No duplicate ids are expected.
        int id = candidate_list.candidate(i).id();
        // EXPECT_EQ(iterator, iterator) might cause compile error in specific
        // environment.
        EXPECT_TRUE(id_set.end() == id_set.find(id));
        id_set.insert(id);
      }
    }
    // Sub candidate list shouldn't be duplicated.
    EXPECT_EQ(sub_cand_list_count, 1);
  }
}

TEST_F(EngineConverterTest, AppendCandidateListForRequestTypes) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  SetState(EngineConverterInterface::SUGGESTION, &converter);
  Segments segments;

  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::SUGGESTION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    EXPECT_FALSE(candidate_list.focused());
  }

  segments.Clear();
  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::PARTIAL_SUGGESTION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    EXPECT_FALSE(candidate_list.focused());
  }

  segments.Clear();
  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::PARTIAL_PREDICTION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    EXPECT_FALSE(candidate_list.focused());
  }
}

TEST_F(EngineConverterTest, ReloadConfig) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetAiueo(&segments);
  composer_->InsertCharacterPreedit("あいうえお");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("aiueo");
  EXPECT_TRUE(converter.Convert(*composer_));
  converter.SetCandidateListVisible(true);

  {  // Set OperationPreferences
    converter.set_use_cascading_window(false);
    converter.set_selection_shortcut(config::Config::SHORTCUT_123456789);
    EXPECT_TRUE(IsCandidateListVisible(converter));
  }
  {  // Check the config update
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.candidate(0).annotation().shortcut(), "1");
    EXPECT_EQ(candidate_window.candidate(1).annotation().shortcut(), "2");
  }

  {  // Set OperationPreferences #2
    converter.set_use_cascading_window(false);
    converter.set_selection_shortcut(config::Config::NO_SHORTCUT);
  }
  {  // Check the config update
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_TRUE(candidate_window.candidate(0).annotation().shortcut().empty());
    EXPECT_TRUE(candidate_window.candidate(1).annotation().shortcut().empty());
  }
}

TEST_F(EngineConverterTest, OutputAllCandidateWords) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";
  composer_->InsertCharacterPreedit(kKamabokono + kInbou);
  FillT13Ns(&segments, composer_.get());

  commands::Output output;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  {
    ASSERT_TRUE(converter.IsActive());
    EXPECT_FALSE(IsCandidateListVisible(converter));

    output.Clear();
    converter.PopOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
    EXPECT_TRUE(output.has_all_candidate_words());

    EXPECT_EQ(output.all_candidate_words().focused_index(), 0);
    EXPECT_EQ(output.all_candidate_words().category(), commands::CONVERSION);
    // [ "かまぼこの", "カマボコの", "カマボコノ" (t13n), "かまぼこの" (t13n),
    //   "ｶﾏﾎﾞｺﾉ" (t13n) ]
    EXPECT_EQ(output.all_candidate_words().candidates_size(), 5);
  }

  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  {
    ASSERT_TRUE(converter.IsActive());
    EXPECT_TRUE(IsCandidateListVisible(converter));

    output.Clear();
    converter.PopOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_TRUE(output.has_all_candidate_words());

    EXPECT_EQ(output.all_candidate_words().focused_index(), 1);
    EXPECT_EQ(output.all_candidate_words().category(), commands::CONVERSION);
    // [ "かまぼこの", "カマボコの", "カマボコノ" (t13n), "かまぼこの" (t13n),
    //   "ｶﾏﾎﾞｺﾉ" (t13n) ]
    EXPECT_EQ(output.all_candidate_words().candidates_size(), 5);
  }

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  Mock::VerifyAndClearExpectations(&mock_converter);
  {
    ASSERT_TRUE(converter.IsActive());
    EXPECT_FALSE(IsCandidateListVisible(converter));

    output.Clear();
    converter.PopOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
    EXPECT_TRUE(output.has_all_candidate_words());

    EXPECT_EQ(output.all_candidate_words().focused_index(), 0);
    EXPECT_EQ(output.all_candidate_words().category(), commands::CONVERSION);
    // [ "陰謀", "印房", "インボウ" (t13n), "いんぼう" (t13n), "ｲﾝﾎﾞｳ" (t13n) ]
    EXPECT_EQ(output.all_candidate_words().candidates_size(), 5);
  }
}

TEST_F(EngineConverterTest, GetPreeditAndGetConversion) {
  Segments segments;

  Segment* segment;
  converter::Candidate* candidate;

  segment = segments.add_segment();
  segment->set_segment_type(Segment::HISTORY);
  segment->set_key("[key:history1]");
  candidate = segment->add_candidate();
  candidate->content_key = "[content_key:history1-1]";
  candidate = segment->add_candidate();
  candidate->content_key = "[content_key:history1-2]";

  segment = segments.add_segment();
  segment->set_segment_type(Segment::FREE);
  segment->set_key("[key:conversion1]");
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion1-1]";
  candidate->content_key = "[content_key:conversion1-1]";
  candidate->value = "[value:conversion1-1]";
  candidate->content_value = "[content_value:conversion1-1]";
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion1-2]";
  candidate->content_key = "[content_key:conversion1-2]";
  candidate->value = "[value:conversion1-2]";
  candidate->content_value = "[content_value:conversion1-2]";
  {
    // PREDICTION
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
    EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
        .WillOnce(Return(true));
    converter.Predict(*composer_);
    converter.CandidateNext(*composer_);
    std::string preedit;
    GetPreedit(converter, 0, 1, &preedit);
    EXPECT_EQ(preedit, "[content_key:conversion1-2]");
    std::string conversion;
    GetConversion(converter, 0, 1, &conversion);
    EXPECT_EQ(conversion, "[value:conversion1-2]");
  }
  {
    // SUGGESTION
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Suggest(*composer_, Context::default_instance());
    std::string preedit;
    GetPreedit(converter, 0, 1, &preedit);
    EXPECT_EQ(preedit, "[content_key:conversion1-1]");
    std::string conversion;
    GetConversion(converter, 0, 1, &conversion);
    EXPECT_EQ(conversion, "[value:conversion1-1]");
  }
  segment = segments.add_segment();
  segment->set_segment_type(Segment::FREE);
  segment->set_key("[key:conversion2]");
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion2-1]";
  candidate->content_key = "[content_key:conversion2-1]";
  candidate->value = "[value:conversion2-1]";
  candidate->content_value = "[content_value:conversion2-1]";
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion2-2]";
  candidate->content_key = "[content_key:conversion2-2]";
  candidate->value = "[value:conversion2-2]";
  candidate->content_value = "[content_value:conversion2-2]";
  {
    // CONVERSION
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
        .WillOnce(Return(true));
    converter.Convert(*composer_);
    converter.CandidateNext(*composer_);
    std::string preedit;
    GetPreedit(converter, 0, 2, &preedit);
    EXPECT_EQ(preedit, "[key:conversion1][key:conversion2]");
    std::string conversion;
    GetConversion(converter, 0, 2, &conversion);
    EXPECT_EQ(conversion, "[value:conversion1-2][value:conversion2-1]");
  }
}

TEST_F(EngineConverterTest, GetAndSetSegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;

  // Set history segments.
  const std::string kHistoryInput[] = {"車で", "行く"};
  for (size_t i = 0; i < std::size(kHistoryInput); ++i) {
    Segment* segment = segments.add_segment();
    segment->set_segment_type(Segment::HISTORY);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->value = kHistoryInput[i];
  }
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(segments));
  converter.CommitPreedit(*composer_, Context::default_instance());

  Segments src;
  GetSegments(converter, &src);
  ASSERT_EQ(src.history_segments_size(), 2);
  EXPECT_EQ(src.history_segment(0).candidate(0).value, "車で");
  EXPECT_EQ(src.history_segment(1).candidate(0).value, "行く");

  src.mutable_history_segment(0)->mutable_candidate(0)->value = "歩いて";
  Segment* segment = src.add_segment();
  segment->set_segment_type(Segment::FREE);
  converter::Candidate* candidate = segment->add_candidate();
  candidate->value = "?";

  SetSegments(src, &converter);

  Segments dest;
  GetSegments(converter, &dest);

  ASSERT_EQ(dest.history_segments_size(), 2);
  ASSERT_EQ(dest.conversion_segments_size(), 1);
  EXPECT_EQ(dest.history_segment(0).candidate(0).value,
            src.history_segment(0).candidate(0).value);
  EXPECT_EQ(dest.history_segment(1).candidate(0).value,
            src.history_segment(1).candidate(0).value);
  EXPECT_EQ(dest.history_segment(2).candidate(0).value,
            src.history_segment(2).candidate(0).value);
}

TEST_F(EngineConverterTest, Clone) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter src(mock_converter, request_, config_);

  {  // create source converter
    Segments segments;
    SetKamaboko(&segments);

    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));

    src.set_use_cascading_window(false);
    src.set_selection_shortcut(config::Config::SHORTCUT_123456789);
  }

  {  // validation
    // Copy and validate
    std::unique_ptr<EngineConverter> dest(src.Clone());
    ASSERT_TRUE(dest.get() != nullptr);
    ExpectSameEngineConverter(src, *dest);

    // Convert source
    EXPECT_TRUE(src.Convert(*composer_));
    EXPECT_TRUE(src.IsActive());

    // Convert destination and validate
    EXPECT_TRUE(dest->Convert(*composer_));
    ExpectSameEngineConverter(src, *dest);

    // Copy converted and validate
    dest.reset(src.Clone());
    ASSERT_TRUE(dest.get() != nullptr);
    ExpectSameEngineConverter(src, *dest);
  }
}

// Suggest() in the suggestion state was not accepted.  (http://b/1948334)
TEST_F(EngineConverterTest, Issue1948334) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  {  // Initialize mock segments for the first suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  segments.Clear();
  {  // Initialize mock segments for the second suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("もず");
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
  }
  composer_->InsertCharacterPreedit("もず");

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should be merged with the previous suggestions.
    EXPECT_EQ(candidate_window.size(), 1);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_FALSE(candidate_window.has_focused_index());
  }
}

TEST_F(EngineConverterTest, Issue1960362) {
  // Testcase against http://b/1960362, a candidate list was not
  // updated when ConvertToTransliteration changed the size of segments.

  table_->AddRule("zyu", "ZYU", "");
  table_->AddRule("jyu", "ZYU", "");
  table_->AddRule("tt", "XTU", "t");
  table_->AddRule("ta", "TA", "");

  composer_->InsertCharacter("j");
  composer_->InsertCharacter("y");
  composer_->InsertCharacter("u");
  composer_->InsertCharacter("t");

  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments.add_segment();
    segment->set_key("ZYU");
    candidate = segment->add_candidate();
    candidate->value = "[ZYU]";
    candidate->content_key = "[ZYU]";

    segment = segments.add_segment();
    segment->set_key("t");
    candidate = segment->add_candidate();
    candidate->value = "[t]";
    candidate->content_key = "[t]";
  }

  Segments resized_segments;
  {
    Segment* segment = resized_segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("ZYUt");
    candidate = segment->add_candidate();
    candidate->value = "[ZYUt]";
    candidate->content_key = "[ZYUt]";
  }
  FillT13Ns(&segments, composer_.get());
  FillT13Ns(&resized_segments, composer_.get());

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_CALL(*mock_converter, ResizeSegment(_, _, _, _))
      .WillRepeatedly(DoAll(SetArgPointee<0>(resized_segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  EXPECT_FALSE(IsCandidateListVisible(converter));

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
  EXPECT_TRUE(output.has_preedit());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Preedit& conversion = output.preedit();
  EXPECT_EQ(conversion.segment(0).value(), "jyut");
}

TEST_F(EngineConverterTest, Issue1978201) {
  // This is a unittest against http://b/1978201
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  composer_->InsertCharacterPreedit(kChars_Mo);

  {  // Initialize mock segments for prediction
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozuku;
    candidate->content_key = kChars_Mozuku;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }

  // Prediction
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillRepeatedly(DoAll(SetArgPointee<2>(segments), Return(true)));

  EXPECT_TRUE(converter.Predict(*composer_));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the conversion
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), kChars_Mozuku);
  }

  // Meaningless segment manipulations.
  converter.SegmentWidthShrink(*composer_);
  converter.SegmentFocusLeft();
  converter.SegmentFocusLast();

  {  // Check the conversion again
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), kChars_Mozuku);
  }
}

TEST_F(EngineConverterTest, Issue1981020) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  // "〜〜〜〜" U+301C * 4
  const std::string wave_dash_301c = "〜〜〜〜";
  composer_->InsertCharacterPreedit(wave_dash_301c);
  Segments segments;
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SaveArgPointee<1>(&segments));
  converter.CommitPreedit(*composer_, Context::default_instance());

  if constexpr (port::IsWindows()) {
    // "～～～～" U+FF5E * 4
    const std::string fullwidth_tilde_ff5e = "～～～～";
    EXPECT_EQ(segments.conversion_segment(0).candidate(0).value,
              fullwidth_tilde_ff5e);
    EXPECT_EQ(segments.conversion_segment(0).candidate(0).content_value,
              fullwidth_tilde_ff5e);
  } else {
    EXPECT_EQ(segments.conversion_segment(0).candidate(0).value,
              wave_dash_301c);
    EXPECT_EQ(segments.conversion_segment(0).candidate(0).content_value,
              wave_dash_301c);
  }
}

TEST_F(EngineConverterTest, Issue2029557) {
  // Unittest against http://b/2029557
  // a<tab><F6> raised a DCHECK error.
  auto mock_converter = std::make_shared<MockConverter>();

  EngineConverter converter(mock_converter, request_, config_);
  // Composition (as "a")
  composer_->InsertCharacterPreedit("a");

  // Prediction (as <tab>)
  Segments segments;
  SetAiueo(&segments);
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
  EXPECT_TRUE(converter.Predict(*composer_));
  EXPECT_TRUE(converter.IsActive());

  // Transliteration (as <F6>)
  segments.Clear();
  Segment* segment = segments.add_segment();
  segment->set_key("a");
  converter::Candidate* candidate = segment->add_candidate();
  candidate->value = "a";

  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HIRAGANA));
  EXPECT_TRUE(converter.IsActive());
}

TEST_F(EngineConverterTest, Issue2031986) {
  // Unittest against http://b/2031986
  // aaaaa<Shift+Enter> raised a CRT error.
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  {  // Initialize a suggest result triggered by "aaaa".
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("aaaa");
    converter::Candidate* candidate;
    candidate = segment->add_candidate();
    candidate->value = "AAAA";
    candidate = segment->add_candidate();
    candidate->value = "Aaaa";
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  // Get suggestion
  composer_->InsertCharacterPreedit("aaaa");
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_TRUE(converter.IsActive());

  {  // Initialize no suggest result triggered by "aaaaa".
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("aaaaa");
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(false)));
  }
  // Hide suggestion
  composer_->InsertCharacterPreedit("a");
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, Issue2040116) {
  // Unittest against http://b/2040116
  //
  // It happens when the first Predict returns results but the next
  // MaybeExpandPrediction does not return any results.  That's a
  // trick by GoogleSuggest.
  auto mock_converter = std::make_shared<MockConverter>();

  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterPreedit("G");

  {
    // Initialize no predict result.
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("G");
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillOnce(DoAll(SetArgPointee<2>(segments), Return(false)));
  }
  // Get prediction
  EXPECT_FALSE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_FALSE(converter.IsActive());

  {
    // Initialize a suggest result triggered by "G".
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("G");
    converter::Candidate* candidate;
    candidate = segment->add_candidate();
    candidate->value = "GoogleSuggest";
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
  }
  // Get prediction again
  EXPECT_TRUE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "GoogleSuggest");
  }

  {
    // Initialize no predict result triggered by "G".  It's possible
    // by Google Suggest.
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("G");
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .Times(0);
  }
  // Hide prediction
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 0));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "GoogleSuggest");

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.candidate_size(), 1);
  }
}

TEST_F(EngineConverterTest, GetReadingText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  const char* kKanjiAiueo = "阿伊宇江於";
  // Set up Segments for reverse conversion.
  Segments reverse_segments;
  Segment* segment;
  segment = reverse_segments.add_segment();
  segment->set_key(kKanjiAiueo);
  converter::Candidate* candidate;
  candidate = segment->add_candidate();
  // For reverse conversion, key is the original kanji string.
  candidate->key = kKanjiAiueo;
  candidate->value = kChars_Aiueo;
  EXPECT_CALL(*mock_converter,
              StartReverseConversion(_, absl::string_view(kKanjiAiueo)))
      .WillOnce(DoAll(SetArgPointee<0>(reverse_segments), Return(true)));
  std::string reading;
  EXPECT_TRUE(converter.GetReadingText(kKanjiAiueo, &reading));
  EXPECT_EQ(reading, kChars_Aiueo);
}

TEST_F(EngineConverterTest, ZeroQuerySuggestion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Set up a mock suggestion result.
  Segments segments;
  Segment* segment;
  segment = segments.add_segment();
  segment->set_key("");
  segment->add_candidate()->value = "search";
  segment->add_candidate()->value = "input";
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(composer_->Empty());
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), "search");
    EXPECT_EQ(candidate_window.candidate(1).value(), "input");
  }
}

TEST(EngineConverterResetTest, Reset) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter);
  EXPECT_CALL(*mock_converter, ResetConversion(_));
  converter.Reset();
}

TEST(EngineConverterRevertTest, Revert) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter);
  EXPECT_CALL(*mock_converter, RevertConversion(_));
  converter.Revert();
}

TEST_F(EngineConverterTest, DeleteCandidateFromHistory) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, _, _))
      .WillRepeatedly(Return(true));

  // No valid segments / focused candidate list
  EXPECT_FALSE(converter.DeleteCandidateFromHistory(std::nullopt));
  EXPECT_FALSE(converter.DeleteCandidateFromHistory(1));

  {
    // Set segments
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit(kChars_Aiueo);
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    converter.Convert(*composer_);
  }
  EXPECT_TRUE(converter.DeleteCandidateFromHistory(std::nullopt));
  EXPECT_TRUE(converter.DeleteCandidateFromHistory(1));
  // Invalid candidate id
  EXPECT_FALSE(converter.DeleteCandidateFromHistory(-100));
}

TEST_F(EngineConverterTest, CommitHead) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterPreedit(kChars_Aiueo);

  size_t committed_size;
  converter.CommitHead(1, *composer_, &committed_size);
  EXPECT_EQ(committed_size, 1);
  composer_->DeleteAt(0);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Result& result = output.result();
  EXPECT_EQ(result.value(), "あ");
  EXPECT_EQ(result.key(), "あ");
  std::string preedit = composer_->GetStringForPreedit();
  EXPECT_EQ(preedit, "いうえお");

  converter.CommitHead(3, *composer_, &committed_size);
  EXPECT_EQ(committed_size, 3);
  composer_->DeleteAt(0);
  composer_->DeleteAt(0);
  composer_->DeleteAt(0);
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Result& result2 = output.result();
  EXPECT_EQ(result2.value(), "いうえ");
  EXPECT_EQ(result2.key(), "いうえ");
  preedit = composer_->GetStringForPreedit();
  EXPECT_EQ(preedit, "お");
}

TEST_F(EngineConverterTest, CommandCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetAiueo(&segments);
  composer_->InsertCharacterPreedit("あいうえお");
  FillT13Ns(&segments, composer_.get());
  // set COMMAND_CANDIDATE.
  SetCommandCandidate(&segments, 0, 0, converter::Candidate::DEFAULT_COMMAND);
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));

  converter.Commit(*composer_, Context::default_instance());
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
}

TEST_F(EngineConverterTest, CommandCandidateWithCommitCommands) {
  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";
  composer_->InsertCharacterPreedit(kKamabokono + kInbou);

  {
    // The first candidate is a command candidate, so
    // CommitFirstSegment resets all conversion.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetKamaboko(&segments);
    SetCommandCandidate(&segments, 0, 0, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Convert(*composer_);

    size_t committed_size = 0;
    converter.CommitFirstSegment(*composer_, Context::default_instance(),
                                 &committed_size);
    EXPECT_EQ(committed_size, 0);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(converter.IsActive());
    EXPECT_FALSE(output.has_result());
  }

  {
    // The second candidate is a command candidate, so
    // CommitFirstSegment commits all conversion.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetKamaboko(&segments);
    SetCommandCandidate(&segments, 1, 0, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Convert(*composer_);

    size_t committed_size = 0;
    converter.CommitFirstSegment(*composer_, Context::default_instance(),
                                 &committed_size);
    EXPECT_EQ(committed_size, Util::CharsLen(kKamabokono));

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(converter.IsActive());
    EXPECT_TRUE(output.has_result());
  }

  {
    // The selected suggestion with Id is a command candidate.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Suggest(*composer_, Context::default_instance());

    size_t committed_size = 0;
    EXPECT_FALSE(converter.CommitSuggestionById(
        0, *composer_, Context::default_instance(), &committed_size));
    EXPECT_EQ(committed_size, 0);
  }

  {
    // The selected suggestion with Index is a command candidate.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 1, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Suggest(*composer_, Context::default_instance());

    size_t committed_size = 0;
    EXPECT_FALSE(converter.CommitSuggestionByIndex(
        1, *composer_, Context::default_instance(), &committed_size));
    EXPECT_EQ(committed_size, 0);
  }
}

TEST_F(EngineConverterTest, ExecuteCommandCandidate) {
  // Enable Incognito mode
  {
    config_->set_incognito_mode(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::ENABLE_INCOGNITO_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_TRUE(output.config().incognito_mode());
    EXPECT_FALSE(config_->incognito_mode());
  }

  // Disable Incognito mode
  {
    config_->set_incognito_mode(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::DISABLE_INCOGNITO_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_FALSE(output.config().incognito_mode());
    EXPECT_FALSE(config_->incognito_mode());
  }

  // Enable Presentation mode
  {
    config_->set_presentation_mode(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::ENABLE_PRESENTATION_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_TRUE(output.config().presentation_mode());
    EXPECT_FALSE(config_->presentation_mode());
  }

  // Disable Presentation mode
  {
    config_->set_incognito_mode(true);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::DISABLE_PRESENTATION_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_FALSE(output.config().presentation_mode());
    EXPECT_FALSE(config_->presentation_mode());
  }
}

TEST_F(EngineConverterTest, PropagateConfigToRenderer) {
  // Disable information_list_config()
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    commands::Output output;
    composer_->InsertCharacterPreedit(kChars_Aiueo);
    converter.Convert(*composer_);

    EXPECT_FALSE(IsCandidateListVisible(converter));
    output.Clear();
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_config());

    converter.CandidateNext(*composer_);
    EXPECT_TRUE(IsCandidateListVisible(converter));
    output.Clear();
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_config());
  }
}

TEST_F(EngineConverterTest, ConversionFail) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Conversion fails.
  {
    // segments doesn't have any candidates.
    Segments segments;
    segments.add_segment()->set_key(kChars_Aiueo);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(false)));
    composer_->InsertCharacterPreedit(kChars_Aiueo);

    // Falls back to composition state.
    EXPECT_FALSE(converter.Convert(*composer_));
    Mock::VerifyAndClearExpectations(&mock_converter);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_TRUE(converter.CheckState(EngineConverterInterface::COMPOSITION));

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
    EXPECT_FALSE(IsCandidateListVisible(converter));
  }

  composer_->Reset();

  // Suggestion succeeds and conversion fails.
  {
    Segments segments;
    SetAiueo(&segments);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    composer_->InsertCharacterPreedit(kChars_Aiueo);

    EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
    Mock::VerifyAndClearExpectations(&mock_converter);
    EXPECT_TRUE(IsCandidateListVisible(converter));
    EXPECT_TRUE(converter.CheckState(EngineConverterInterface::SUGGESTION));

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    segments.Clear();
    output.Clear();

    // segments doesn't have any candidates.
    segments.add_segment()->set_key(kChars_Aiueo);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(false)));

    // Falls back to composition state.
    EXPECT_FALSE(converter.Convert(*composer_));
    Mock::VerifyAndClearExpectations(&mock_converter);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_TRUE(converter.CheckState(EngineConverterInterface::COMPOSITION));

    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
  }
}

TEST_F(EngineConverterTest, ResetByClientRevision) {
  const int32_t kRevision = 0x1234;

  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Context context;

  // Initialize the session converter with given context age.
  EXPECT_CALL(*mock_converter, ResetConversion(_));
  context.set_revision(kRevision);
  converter.OnStartComposition(context);
  EXPECT_CALL(*mock_converter, RevertConversion(_));
  converter.Revert();

  // OnStartComposition with different context age causes Reset()
  EXPECT_CALL(*mock_converter, ResetConversion(_));
  context.set_revision(kRevision + 1);
  converter.OnStartComposition(context);
}

TEST_F(EngineConverterTest, ResetByPrecedingText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // no preceding_text -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    converter.OnStartComposition(Context::default_instance());
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }

  // preceding_text == history_segments -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text(kChars_Aiueo);
    converter.OnStartComposition(context);
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }

  // preceding_text == "" && history_segments != "" -> Reset should be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text("");
    EXPECT_CALL(*mock_converter, ResetConversion(_));
    converter.OnStartComposition(context);
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }

  // preceding_text != "" && preceding_text.EndsWith(history_segments).
  //    -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text(kChars_Aiueo);
    converter.OnStartComposition(context);
  }

  // preceding_text != "" && history_segments.EndsWith(preceding_text).
  //    -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text(kChars_Aiueo);
    converter.OnStartComposition(context);
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }
}

TEST_F(EngineConverterTest, ReconstructHistoryByPrecedingText) {
  constexpr uint16_t kId = 1234;
  constexpr char kKey[] = "1";
  constexpr char kValue[] = "1";

  // Set up the result which mock_converter.ReconstructHistory() returns.
  Segments mock_result;
  {
    Segment* segment = mock_result.add_segment();
    segment->set_key(kKey);
    segment->set_segment_type(Segment::HISTORY);
    converter::Candidate* candidate = segment->push_back_candidate();
    candidate->rid = kId;
    candidate->lid = kId;
    candidate->content_key = kKey;
    candidate->key = kKey;
    candidate->content_value = kValue;
    candidate->value = kValue;
    candidate->attributes = converter::Attribute::NO_LEARNING;
  }

  // With revision
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    EXPECT_CALL(*mock_converter, ReconstructHistory(_, absl::string_view(kKey)))
        .WillOnce(DoAll(SetArgPointee<0>(mock_result), Return(true)));

    Context context;
    context.set_revision(0);
    context.set_preceding_text(kKey);
    // History segments should be reconstructed by this call.
    converter.OnStartComposition(context);
    EXPECT_THAT(GetSegments(converter), EqualsSegments(mock_result));

    // Increment the revision. Since the history segments for kKey was already
    // constructed, ReconstructHistory should not be called.
    context.set_revision(1);
    context.set_preceding_text(kKey);
    converter.OnStartComposition(context);
  }

  // Without revision
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    EXPECT_CALL(*mock_converter, ReconstructHistory(_, absl::string_view(kKey)))
        .WillOnce(DoAll(SetArgPointee<0>(mock_result), Return(true)));

    Context context;
    context.set_preceding_text(kKey);
    converter.OnStartComposition(context);
    // History segments should be reconstructed by this call.
    converter.OnStartComposition(context);
    EXPECT_THAT(GetSegments(converter), EqualsSegments(mock_result));

    // Revision is not present but, since the history segments for kKey was
    // already constructed, ReconstructHistory should not be called.
    context.set_preceding_text(kKey);
    converter.OnStartComposition(context);
  }
}

// Test whether Request::candidate_page_size is correctly propagated to
// CandidateList.page_size in EngineConverter.  The tests for the behavior
// of CandidateList.page_size is in session/internal/candidate_list_test.cc
TEST_F(EngineConverterTest, CandidatePageSize) {
  constexpr size_t kPageSize = 3;
  request_->set_candidate_page_size(kPageSize);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  EXPECT_EQ(GetCandidateList(converter).page_size(), kPageSize);
}

// Test output.result.tokens is filled on commit.
TEST_F(EngineConverterTest, ResultTokens) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("きょうは");
    candidate = segment->add_candidate();
    candidate->key = "きょうは";
    candidate->value = "今日は";
    candidate->content_key = "きょう";
    candidate->content_value = "今日";
    candidate->lid = 100;
    candidate->rid = 101;
  }
  {
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("はれ");
    candidate = segment->add_candidate();
    candidate->key = "はれ";
    candidate->value = "晴れ";
    candidate->content_key = candidate->key;
    candidate->content_value = candidate->value;
    candidate->lid = 200;
    candidate->rid = 201;
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうははれ");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  commands::Output output;
  converter.Commit(*composer_, Context::default_instance());
  converter.FillOutput(*composer_, &output);

  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().tokens_size(), 3);
  EXPECT_EQ(output.result().tokens(0).key(), "きょう");
  EXPECT_EQ(output.result().tokens(0).value(), "今日");
  EXPECT_EQ(output.result().tokens(0).lid(), 100);
  EXPECT_EQ(output.result().tokens(0).rid(), -1);

  EXPECT_EQ(output.result().tokens(1).key(), "は");
  EXPECT_EQ(output.result().tokens(1).value(), "は");
  EXPECT_EQ(output.result().tokens(1).lid(), -1);
  EXPECT_EQ(output.result().tokens(1).rid(), 101);

  EXPECT_EQ(output.result().tokens(2).key(), "はれ");
  EXPECT_EQ(output.result().tokens(2).value(), "晴れ");
  EXPECT_EQ(output.result().tokens(2).lid(), 200);
  EXPECT_EQ(output.result().tokens(2).rid(), 201);
}

TEST_F(EngineConverterTest, ResultTokensWithInnerSegements) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("きょうははれ");
    candidate = segment->add_candidate();
    candidate->key = "きょうははれ";
    candidate->value = "今日は晴れ";
    candidate->content_key = "きょうははれ";
    candidate->content_value = "今日は晴れ";
    candidate->lid = 100;
    candidate->rid = 201;
    candidate->inner_segment_boundary = converter::BuildInnerSegmentBoundary(
        {// len("きょうは"), len("今日"), len("きょう"), len("今日")
         {12, 9, 9, 6},
         // len("はれ"), len("晴れ"), len("はれ"), len("晴れ")
         {6, 6, 6, 6}},
        candidate->key, candidate->value);
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうははれ");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  commands::Output output;
  converter.Commit(*composer_, Context::default_instance());
  converter.FillOutput(*composer_, &output);

  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().tokens_size(), 3);
  EXPECT_EQ(output.result().tokens(0).key(), "きょう");
  EXPECT_EQ(output.result().tokens(0).value(), "今日");
  EXPECT_EQ(output.result().tokens(0).lid(), 100);
  EXPECT_EQ(output.result().tokens(0).rid(), -1);

  EXPECT_EQ(output.result().tokens(1).key(), "は");
  EXPECT_EQ(output.result().tokens(1).value(), "は");
  EXPECT_EQ(output.result().tokens(1).lid(), -1);
  EXPECT_EQ(output.result().tokens(1).rid(), -1);

  EXPECT_EQ(output.result().tokens(2).key(), "はれ");
  EXPECT_EQ(output.result().tokens(2).value(), "晴れ");
  EXPECT_EQ(output.result().tokens(2).lid(), -1);
  EXPECT_EQ(output.result().tokens(2).rid(), 201);
}

TEST_F(EngineConverterTest, CommitContext) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  EXPECT_CALL(*mock_converter, CommitContext(_)).WillOnce(Return());
  converter.CommitContext(*composer_, Context::default_instance());
}

TEST_F(EngineConverterTest, ConvertWithContext) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  commands::Context context;
  context.set_preceding_text("left_context");
  context.set_following_text("right_context");

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce([&](const ConversionRequest& req, Segments* segments) {
        EXPECT_EQ(req.context().preceding_text(), "left_context");
        EXPECT_EQ(req.context().following_text(), "right_context");
        SetAiueo(segments);
        return true;
      });

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_, context));
}

TEST_F(EngineConverterTest, PredictWithContext) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  commands::Context context;
  context.set_preceding_text("left_context");
  context.set_following_text("right_context");

  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce([&](const ConversionRequest& req,
                    const Segment& previous_suggestions, Segments* segments) {
        EXPECT_EQ(req.context().preceding_text(), "left_context");
        EXPECT_EQ(req.context().following_text(), "right_context");
        SetAiueo(segments);
        return true;
      });

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Predict(*composer_, context));
}

TEST_F(EngineConverterTest, FullSentenceCandidateInConversion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしは");
    converter::Candidate* cand0 = seg0->add_candidate();
    cand0->value = "私";
    cand0->key = "わたし";
    cand0->content_key = "わたし";

    converter::Candidate* cand1 = seg0->add_candidate();
    cand1->value = "私は";
    cand1->key = "わたしは";
    cand1->content_key = "わたしは";
    cand1->converted_segment_count = 2;
    cand1->lid = 10;
    cand1->rid = 20;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("は");
    converter::Candidate* cand2 = seg1->add_candidate();
    cand2->value = "は";
    cand2->key = "は";
    cand2->content_key = "は";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしは");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Default: candidate 0 is focused -> 2 segments rendered
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "私");
    EXPECT_EQ(output.preedit().segment(1).value(), "は");
  }

  // Move candidate to candidate 1 (FULL_SENTENCE)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Now candidate 1 is focused -> 1 segment rendered for the full sentence
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 1);
    EXPECT_EQ(output.preedit().segment(0).value(), "私は");
  }

  // Commit the conversion with candidate 1 (FULL_SENTENCE)
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _)).WillOnce(Return());

  commands::Output output;
  converter.Commit(*composer_, Context::default_instance());
  converter.FillOutput(*composer_, &output);

  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().value(), "私は");
  EXPECT_EQ(output.result().key(), "わたしは");
}

TEST_F(EngineConverterTest, MultiSegmentCandidateAtNonZeroIndex) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("きょう");
    converter::Candidate* cand0 = seg0->add_candidate();
    cand0->value = "今日";
    cand0->key = "きょう";
    cand0->content_key = "きょう";

    Segment* seg1 = segments.add_segment();
    seg1->set_key("はいい");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "は";
    cand1_0->key = "は";
    cand1_0->content_key = "は";

    converter::Candidate* cand1_1 = seg1->add_candidate();
    cand1_1->value = "は良い";
    cand1_1->key = "はいい";
    cand1_1->content_key = "はいい";
    cand1_1->converted_segment_count = 2;

    Segment* seg2 = segments.add_segment();
    seg2->set_key("いい");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "良い";
    cand2_0->key = "いい";
    cand2_0->content_key = "いい";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいい");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Focus segment 1
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();

  // Select candidate 1 on segment 1 (converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 1, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should show 2 segments: seg 0 ("今日", unfocused) and seg 1
  // ("は良い", focused)
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "今日");
    EXPECT_EQ(output.preedit().segment(1).value(), "は良い");
  }
}

TEST_F(EngineConverterTest, ResizeMultiSegmentCandidateWidth) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしの");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "私の";
    cand0_0->key = "わたしの";
    cand0_0->content_key = "わたしの";

    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "私の名前は";
    cand0_1->key = "わたしのなまえは";
    cand0_1->content_key = "わたしのなまえは";
    cand0_1->converted_segment_count = 2;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("なまえは");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "名前は";
    cand1_0->key = "なまえは";
    cand1_0->content_key = "なまえは";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("なかのです");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "中野です";
    cand2_0->key = "なかのです";
    cand2_0->content_key = "なかのです";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("私の名前は", key length = 8)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Shrink segment width by 1.
  // Original segment 0 has key_len = 4, but selected candidate has key_len = 8.
  // Target key length is 8 - 1 = 7, so offset_length should be 7 - 4 = 3.
  EXPECT_CALL(*mock_converter, ResizeSegment(_, _, 0, 3))
      .WillOnce(Return(true));
  converter.SegmentWidthShrink(*composer_);
}

TEST_F(EngineConverterTest, FocusRightAfterMultiSegmentCandidateSelection) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしの");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "私の";
    cand0_0->key = "わたしの";
    cand0_0->content_key = "わたしの";

    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "私の名前は";
    cand0_1->key = "わたしのなまえは";
    cand0_1->content_key = "わたしのなまえは";
    cand0_1->converted_segment_count = 2;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("なまえは");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "名前は";
    cand1_0->key = "なまえは";
    cand1_0->content_key = "なまえは";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("なかのです");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "中野です";
    cand2_0->key = "なかのです";
    cand2_0->content_key = "なかのです";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("私の名前は", converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right. SegmentFix commits segment 0 candidate 1.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();

  // The focused segment should now be "なかのです" (index 2 in the 3-segment
  // list when converter mock does not resize segments). Shrinking this segment
  // should invoke ResizeSegment on index 2 with offset -1.
  EXPECT_CALL(*mock_converter, ResizeSegment(_, _, 2, -1))
      .WillOnce(Return(true));
  converter.SegmentWidthShrink(*composer_);
}

TEST_F(EngineConverterTest, FocusLeftAfterMultiSegmentCandidateSelection) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしの");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "私の";
    cand0_0->key = "わたしの";
    cand0_0->content_key = "わたしの";
    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "私の名前は";
    cand0_1->key = "わたしのなまえは";
    cand0_1->content_key = "わたしのなまえは";
    cand0_1->converted_segment_count = 2;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("なまえは");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "名前は";
    cand1_0->key = "なまえは";
    cand1_0->content_key = "なまえは";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("なかのです");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "中野です";
    cand2_0->key = "なかのです";
    cand2_0->content_key = "なかのです";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("私の名前は", converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right -> moves to "中野です" (index 2).
  // CommitSegmentValue moves candidate to position 0 without erasing segments.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::FIXED_VALUE);
        segs->mutable_conversion_segment(0)->move_candidate(cand_idx, 0);
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 2);

  // Focus left -> moves back to "私の名前は" (index 0) because
  // GetSegmentSpan(0) == 2.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 2, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusLeft();
  EXPECT_EQ(GetSegmentIndex(converter), 0);

  // Check preedit with "私の名前は" selected: [私の名前は] 中野です
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "私の名前は");
    EXPECT_EQ(output.preedit().segment(1).value(), "中野です");
  }

  // Change candidate on segment 0 back to single-segment candidate "私の"
  // (index 1 after move).
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should now restore "名前は": [私の] 名前は 中野です
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 3);
    EXPECT_EQ(output.preedit().segment(0).value(), "私の");
    EXPECT_EQ(output.preedit().segment(1).value(), "名前は");
    EXPECT_EQ(output.preedit().segment(2).value(), "中野です");
  }
}

TEST_F(EngineConverterTest, FocusNavigationWithSpan3Candidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("とうきょう");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "東京";
    cand0_0->key = "とうきょう";
    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "東京都渋谷区";
    cand0_1->key = "とうきょうとしぶやく";
    cand0_1->converted_segment_count = 3;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("と");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "都";
    cand1_0->key = "と";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("しぶやく");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "渋谷区";
    cand2_0->key = "しぶやく";

    Segment* seg3 = segments.add_segment();
    seg3->set_key("に");
    converter::Candidate* cand3_0 = seg3->add_candidate();
    cand3_0->value = "に";
    cand3_0->key = "に";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("とうきょうとしぶやくに");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("東京都渋谷区", converted_segment_count =
  // 3)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right -> moves to "に" (index 3).
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::FIXED_VALUE);
        segs->mutable_conversion_segment(0)->move_candidate(cand_idx, 0);
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 3);

  // Focus left -> moves back to "東京都渋谷区" (index 0) because
  // GetSegmentSpan(0) == 3.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 3, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusLeft();
  EXPECT_EQ(GetSegmentIndex(converter), 0);

  // Check preedit: [東京都渋谷区] に
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "東京都渋谷区");
    EXPECT_EQ(output.preedit().segment(1).value(), "に");
  }

  // Change back to single-segment candidate "東京" (index 1 after move).
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should restore all segments: [東京] 都 渋谷区 に
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 4);
    EXPECT_EQ(output.preedit().segment(0).value(), "東京");
    EXPECT_EQ(output.preedit().segment(1).value(), "都");
    EXPECT_EQ(output.preedit().segment(2).value(), "渋谷区");
    EXPECT_EQ(output.preedit().segment(3).value(), "に");
  }
}

TEST_F(EngineConverterTest,
       FocusNavigationWithMiddleSegmentMultiSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("きょうは");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "今日は";
    cand0_0->key = "きょうは";

    Segment* seg1 = segments.add_segment();
    seg1->set_key("いい");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "良い";
    cand1_0->key = "いい";
    converter::Candidate* cand1_1 = seg1->add_candidate();
    cand1_1->value = "いい天気";
    cand1_1->key = "いいてんき";
    cand1_1->converted_segment_count = 2;

    Segment* seg2 = segments.add_segment();
    seg2->set_key("てんき");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "天気";
    cand2_0->key = "てんき";

    Segment* seg3 = segments.add_segment();
    seg3->set_key("ですね");
    converter::Candidate* cand3_0 = seg3->add_candidate();
    cand3_0->value = "ですね";
    cand3_0->key = "ですね";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Focus right from seg 0 to seg 1.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 1);

  // Select candidate 1 on segment 1 ("いい天気", converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 1, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right -> moves to "ですね" (index 3).
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 1, 1))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(1)->set_segment_type(
            Segment::FIXED_VALUE);
        segs->mutable_conversion_segment(1)->move_candidate(cand_idx, 0);
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 3);

  // Focus left -> moves back to "いい天気" (index 1) because GetSegmentSpan(1)
  // == 2.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 3, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusLeft();
  EXPECT_EQ(GetSegmentIndex(converter), 1);

  // Check preedit: 今日は [いい天気] ですね
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 3);
    EXPECT_EQ(output.preedit().segment(0).value(), "今日は");
    EXPECT_EQ(output.preedit().segment(1).value(), "いい天気");
    EXPECT_EQ(output.preedit().segment(2).value(), "ですね");
  }

  // Change back to single-segment candidate "良い" (index 1 after move).
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 1, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should restore segment 2: 今日は [良い] 天気 ですね
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 4);
    EXPECT_EQ(output.preedit().segment(0).value(), "今日は");
    EXPECT_EQ(output.preedit().segment(1).value(), "良い");
    EXPECT_EQ(output.preedit().segment(2).value(), "天気");
    EXPECT_EQ(output.preedit().segment(3).value(), "ですね");
  }
}

TEST_F(EngineConverterTest, Commit_FullSentenceCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたしは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私は中野です";
  cand0->key = "わたしはなかのです";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("なかのです");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "中野です";
  cand1->key = "なかのです";

  composer_->InsertCharacterPreedit("わたしはなかのです");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));

  // Commit with full-sentence candidate selected on segment 0 (L1441).
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _));
  converter.Commit(*composer_, commands::Context::default_instance());
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().value(), "私は中野です");
}

TEST_F(EngineConverterTest, GetSegmentSpan_TruncatedWhenFocusIsInsideSpan) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("きょうは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "今日は";
  cand0->key = "きょうは";
  cand0->converted_segment_count = 1;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("いいてんき");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "いい天気";
  cand1->key = "いいてんき";
  cand1->converted_segment_count = 2;

  Segment* seg2 = segments.add_segment();
  seg2->set_key("ですね");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "ですね";
  cand2->key = "ですね";
  cand2->converted_segment_count = 1;

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));

  // Initially focus is at seg0.
  EXPECT_EQ(GetSegmentIndex(converter), 0);
  EXPECT_EQ(GetSegmentSpan(converter, 0), 1);
  EXPECT_EQ(GetSegmentSpan(converter, 1), 2);
  EXPECT_EQ(GetSegmentSpan(converter, 2), 1);

  // Focus right from seg0 to seg1, modifying seg0's candidate count to 2.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(0)
            ->mutable_candidate(0)
            ->converted_segment_count = 2;
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 1);

  // When segment_index_ is 1, GetSegmentSpan(0) has current_index(0) <
  // focused_index(1) and 0 + 2 > 1, so span is truncated to 1 - 0 = 1 (L1633).
  EXPECT_EQ(GetSegmentSpan(converter, 0), 1);
  // GetSegmentSpan for current and later segments should return their normal
  // counts.
  EXPECT_EQ(GetSegmentSpan(converter, 1), 2);
  EXPECT_EQ(GetSegmentSpan(converter, 2), 1);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_preedit());
  ASSERT_EQ(output.preedit().segment_size(), 2);
  EXPECT_EQ(output.preedit().segment(0).value(), "今日は");
  EXPECT_EQ(output.preedit().segment(1).value(), "いい天気");
  EXPECT_EQ(output.preedit().segment(1).annotation(),
            commands::Preedit::Segment::HIGHLIGHT);
}

TEST_F(EngineConverterTest, GetPreeditWithMultiSegmentCandidateKey) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたし");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私の名前は";
  cand0->key = "わたしのなまえは";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("のなまえは");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "の名前は";
  cand1->key = "のなまえは";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("なかのです");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "中野です";
  cand2->key = "なかのです";
  cand2->converted_segment_count = 1;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));

  // Multi-segment candidate on segment 0 (span = 2) + single segment 2:
  std::string preedit;
  GetPreedit(converter, 0, 3, &preedit);
  EXPECT_EQ(preedit, "わたしのなまえはなかのです");

  // Partial ranges:
  preedit.clear();
  GetPreedit(converter, 0, 2, &preedit);
  EXPECT_EQ(preedit, "わたしのなまえは");

  preedit.clear();
  GetPreedit(converter, 2, 1, &preedit);
  EXPECT_EQ(preedit, "なかのです");
}

TEST_F(EngineConverterTest, GetPreedit_FallbackWhenCandidateKeyIsEmpty) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたしは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私は";
  cand0->key = "";  // Empty candidate key with converted_segment_count = 2.
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("なかのです");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "中野です";
  cand1->key = "なかのです";
  cand1->converted_segment_count = 1;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));

  // When cand0->key is empty on a 2-span candidate, it falls back to
  // segment(0).key() ("わたしは") and advances span (2), so only "わたしは"
  // is returned for range [0, 2).
  std::string preedit;
  GetPreedit(converter, 0, 2, &preedit);
  EXPECT_EQ(preedit, "わたしは");
}

TEST_F(EngineConverterTest, IsFullSentenceCandidateSelected) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたしは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私は中野です";
  cand0->key = "わたしはなかのです";
  cand0->converted_segment_count = 3;

  converter::Candidate* cand1 = seg0->push_back_candidate();
  cand1->value = "私の名前は";
  cand1->key = "わたしのなまえは";
  cand1->converted_segment_count = 2;

  converter::Candidate* cand2 = seg0->push_back_candidate();
  cand2->value = "私は";
  cand2->key = "わたしは";
  cand2->converted_segment_count = 1;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("なか");
  converter::Candidate* cand1_0 = seg1->push_back_candidate();
  cand1_0->value = "中";
  cand1_0->key = "なか";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("のです");
  converter::Candidate* cand2_0 = seg2->push_back_candidate();
  cand2_0->value = "野です";
  cand2_0->key = "のです";

  composer_->InsertCharacterPreedit("わたしはなかのです");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));

  // 1. Full-sentence candidate covering all 3 segments (cand0, count = 3 >= 3).
  EXPECT_TRUE(IsFullSentenceCandidateSelected(converter));

  // 2. Partial multi-segment candidate (cand1, count = 2 < 3): returns false.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  EXPECT_FALSE(IsFullSentenceCandidateSelected(converter));

  // 3. Single-segment candidate (cand2, count = 1 < 3): returns false.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 2))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  EXPECT_FALSE(IsFullSentenceCandidateSelected(converter));

  // 4. Focus right to segment 1. Now segment_index_ != 0, so returns false.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 2))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 1);
  EXPECT_FALSE(IsFullSentenceCandidateSelected(converter));
}

TEST_F(EngineConverterTest, CommitFirstSegmentFullSentenceCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("きょうは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "今日は良い天気ですね";
  cand0->key = "きょうはいいてんきですね";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("いいてんきですね");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "良い天気ですね";
  cand1->key = "いいてんきですね";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_TRUE(converter.Convert(*composer_));

  // When full-sentence candidate is selected at segment 0, CommitFirstSegment
  // should commit all segments at once via Commit().
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _));

  commands::Context context;
  size_t consumed_key_size = 12345;
  converter.CommitFirstSegment(*composer_, context, &consumed_key_size);
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, 0);
}

TEST_F(EngineConverterTest, CommitFirstSegmentSingleSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("きょうは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "今日は";
  cand0->key = "きょうは";
  cand0->converted_segment_count = 1;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("いいてんきですね");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "良い天気ですね";
  cand1->key = "いいてんきですね";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_TRUE(converter.Convert(*composer_));

  // Single-segment candidate at segment 0 commits only the first segment.
  EXPECT_CALL(*mock_converter, CommitSegments(_, _)).WillOnce(Return(true));

  commands::Context context;
  size_t consumed_key_size = 0;
  converter.CommitFirstSegment(*composer_, context, &consumed_key_size);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, Util::CharsLen("きょうは"));
}

TEST_F(EngineConverterTest, CommitFirstSegmentPartialMultiSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("ここでは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "ここで履物を";
  cand0->key = "ここではきものを";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("きものを");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "着物を";
  cand1->key = "きものを";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("ぬぐ");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "脱ぐ";
  cand2->key = "ぬぐ";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("ここではきものをぬぐ");
  EXPECT_TRUE(converter.Convert(*composer_));

  EXPECT_CALL(*mock_converter, CommitSegments(_, ::testing::ElementsAre(0)))
      .WillOnce([](Segments* segs, absl::Span<const size_t> ids) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::SUBMITTED);
        segs->erase_segments(segs->history_segments_size(), 1);
        return true;
      });

  commands::Context context;
  size_t consumed_key_size = 0;
  converter.CommitFirstSegment(*composer_, context, &consumed_key_size);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, Util::CharsLen("ここではきものを"));

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.result().value(), "ここで履物を");
  EXPECT_EQ(output.result().key(), "ここではきものを");
}

TEST_F(EngineConverterTest, CommitHeadToFocusedSegmentsMultiSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("ここでは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "ここでは";
  cand0->key = "ここでは";
  converter::Candidate* cand0_multi = seg0->push_back_candidate();
  cand0_multi->value = "ここで履物を";
  cand0_multi->key = "ここではきものを";
  cand0_multi->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("きものを");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "着物を";
  cand1->key = "きものを";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("ぬぐ");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "脱ぐ";
  cand2->key = "ぬぐ";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("ここではきものをぬぐ");
  EXPECT_TRUE(converter.Convert(*composer_));
  converter.CandidateMoveToId(1, *composer_);

  EXPECT_CALL(*mock_converter, CommitSegments(_, ::testing::ElementsAre(1)))
      .WillOnce([](Segments* segs, absl::Span<const size_t> ids) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::SUBMITTED);
        segs->erase_segments(segs->history_segments_size(), 1);
        return true;
      });

  commands::Context context;
  size_t consumed_key_size = 0;
  converter.CommitHeadToFocusedSegments(*composer_, context,
                                        &consumed_key_size);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, Util::CharsLen("ここではきものを"));

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.result().value(), "ここで履物を");
  EXPECT_EQ(output.result().key(), "ここではきものを");
}

}  // namespace engine
}  // namespace mozc
