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
//     * Neither the name of the copyright holder nor the names of its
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

#include "zenz/zenz_model.h"

#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_join.h"
#include "base/util.h"
#include "testing/gunit.h"
#include "zenz/learned_bias.h"
#include "zenz/reading_alignment.h"

namespace mozc::zenz {
namespace {

// A model to run: $MOZC_ZENZ_TEST_MODEL (e.g. bazel test
// --test_env=MOZC_ZENZ_TEST_MODEL=/path/zenz-v3.2-xsmall-Q5_K_M.gguf);
// else the tests are skipped.
std::unique_ptr<ZenzModel> LoadModel() {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') return nullptr;
  absl::StatusOr<std::unique_ptr<ZenzModel>> model =
      ZenzModel::Create(path, ZenzModel::Options());
  if (!model.ok()) return nullptr;
  return *std::move(model);
}

std::vector<std::string> Values(
    const std::vector<ZenzModel::Candidate>& candidates) {
  std::vector<std::string> values;
  for (const ZenzModel::Candidate& c : candidates) values.push_back(c.value);
  return values;
}

// Space, Esc, Space: the calls in between (the completion's reading
// prediction, which clears the cache; keystroke decodes and scoring) leave
// the finished search for Space, so the second Space computes nothing.
TEST(ZenzModelTest, FinishedSearchSurvivesOtherCalls) {
  std::unique_ptr<ZenzModel> model = LoadModel();
  if (model == nullptr) GTEST_SKIP() << "no $MOZC_ZENZ_TEST_MODEL";
  constexpr char kLeft[] = "昨日は";
  constexpr char kReading[] = "いいてんきでしたね";
  const std::vector<ZenzModel::Candidate> first =
      model->Convert(kLeft, "", kReading, 4);
  ASSERT_FALSE(first.empty());
  EXPECT_EQ(model->BeamSearchesForTest(), 1);

  model->PredictReading(kLeft, kReading, 4);
  model->ConvertGreedy(kLeft, "", kReading);
  const std::string values[] = {"いい天気でしたね", "良い天気でしたね"};
  model->ScoreTails(kLeft, "", kReading, values);
  model->PredictReading(kLeft, kReading, 4);
  const std::vector<ZenzModel::Candidate> again =
      model->Convert(kLeft, "", kReading, 4);
  EXPECT_EQ(Values(again), Values(first));
  EXPECT_EQ(model->BeamSearchesForTest(), 1);

  // Another context, beam width or right context is searched anew.
  model->Convert("今日は", "", kReading, 4);
  EXPECT_EQ(model->BeamSearchesForTest(), 2);
  model->Convert("今日は", "", kReading, 5);
  EXPECT_EQ(model->BeamSearchesForTest(), 3);
  model->Convert("今日は", "。", kReading, 5);
  EXPECT_EQ(model->BeamSearchesForTest(), 4);
  // Only the latest search is kept.
  model->Convert(kLeft, "", kReading, 4);
  EXPECT_EQ(model->BeamSearchesForTest(), 5);
}

// For がからのときに, the small and xsmall models write "が辛" and then "い"
// (辛い), which the reading does not go on with. The output goes on with
// what does ("が辛の時に"), not ending at "が辛", which aligns only with 辛
// standing for the rest of the reading. At every keystroke.
TEST(ZenzModelTest, GreedyGoesOnWithTheReading) {
  std::unique_ptr<ZenzModel> model = LoadModel();
  if (model == nullptr) GTEST_SKIP() << "no $MOZC_ZENZ_TEST_MODEL";
  std::vector<std::string> typed;  // one span per reading character
  for (const char* c : {"が", "か", "ら", "の", "と", "き", "に"}) {
    typed.push_back(c);
    const std::string reading = absl::StrJoin(typed, "");
    const ZenzModel::GreedyResult g = model->ConvertGreedy("", "", reading);
    const std::optional<std::vector<AlignedSpan>> spans =
        AlignToSpans(reading, g.value, typed);
    ASSERT_TRUE(spans.has_value()) << reading << " -> " << g.value;
    for (const AlignedSpan& span : *spans) {
      // No character for more than three reading characters.
      EXPECT_FALSE(Util::CharsLen(span.value) == 1 &&
                   Util::CharsLen(span.key) > 3)
          << reading << " -> " << g.value << ": " << span.value << " for "
          << span.key;
    }
  }
}

// A completion (the reading predicted, then converted) between two
// keystrokes leaves the greedy cache: the next keystroke's decode reuses the
// prompt it shares with the last one, and gives what it gives without the
// completion in between.
TEST(ZenzModelTest, ACompletionLeavesTheKeystrokesCache) {
  std::unique_ptr<ZenzModel> model = LoadModel();
  if (model == nullptr) GTEST_SKIP() << "no $MOZC_ZENZ_TEST_MODEL";
  const char* left = "昨日は雨だったが、";
  const ZenzModel::GreedyResult first =
      model->ConvertGreedy(left, "", "きょうはいいてんき");
  ASSERT_FALSE(first.value.empty());
  const ZenzModel::Prediction p =
      model->PredictReading(left, "きょうはいいてんき", 8);
  model->ConvertGreedyAside(std::string(left) + first.value, "",
                            p.reading.empty() ? "です" : p.reading);
  const ZenzModel::GreedyResult next =
      model->ConvertGreedy(left, "", "きょうはいいてんきです");
  const auto [decoded, all] = model->PromptDecodedForTest();
  EXPECT_LT(decoded, all / 2) << decoded << " of " << all;
  // The same as without the completion.
  std::unique_ptr<ZenzModel> fresh = LoadModel();
  ASSERT_NE(fresh, nullptr);
  EXPECT_EQ(next.value,
            fresh->ConvertGreedy(left, "", "きょうはいいてんきです").value);
}

// A long sentence typed a character at a time: the last output is the
// draft, decoded in chunks as far as it is accepted; the result is that of
// a model that decodes the sentence at once.
TEST(ZenzModelTest, ALongDraftGivesTheSameOutput) {
  std::unique_ptr<ZenzModel> model = LoadModel();
  if (model == nullptr) GTEST_SKIP() << "no $MOZC_ZENZ_TEST_MODEL";
  const std::string reading =
      "あしたのかいぎでは、あたらしいきかくについてせつめいしてください";
  std::string typed;
  ZenzModel::GreedyResult last;
  for (absl::string_view c : Util::SplitStringToUtf8Chars(reading)) {
    absl::StrAppend(&typed, c);
    last = model->ConvertGreedy("", "", typed);
  }
  std::unique_ptr<ZenzModel> fresh = LoadModel();
  ASSERT_NE(fresh, nullptr);
  EXPECT_EQ(last.value, fresh->ConvertGreedy("", "", reading).value);
  // The same again: the draft is all accepted.
  EXPECT_EQ(model->ConvertGreedy("", "", reading + "。").value,
            fresh->ConvertGreedy("", "", reading + "。").value);
}

// A learned name (a correction, not triggered): wherever its reading is.
std::shared_ptr<const LearnedBias> NameBias(std::string reading,
                                            std::string surface) {
  LearnedEntry e;
  e.reading = std::move(reading);
  e.original = "誤";
  e.surface = std::move(surface);
  e.kind = LearnedKind::kName;
  return std::make_shared<const LearnedBias>(std::vector<LearnedEntry>{e});
}

// A user dictionary word: only at Mozc's segments.
std::shared_ptr<const LearnedBias> WordBias(std::string reading,
                                            std::string surface) {
  LearnedEntry e;
  e.reading = std::move(reading);
  e.surface = std::move(surface);
  e.kind = LearnedKind::kDictionary;
  return std::make_shared<const LearnedBias>(std::vector<LearnedEntry>{e});
}

// What the calls return, scores included.
struct Outputs {
  std::string greedy;
  std::vector<double> char_probs;
  std::vector<std::string> values;
  std::vector<double> log_probs;
  bool operator==(const Outputs&) const = default;
};

Outputs RunAll(ZenzModel& model, const char* left, const char* reading) {
  Outputs o;
  const ZenzModel::GreedyResult g = model.ConvertGreedy(left, "", reading);
  o.greedy = g.value;
  o.char_probs = g.char_probs;
  for (const ZenzModel::Candidate& c : model.Convert(left, "", reading, 4)) {
    o.values.push_back(c.value);
    o.log_probs.push_back(c.log_prob);
  }
  return o;
}

// Without entries, or with entries none of the inputs has, decoding is as
// without a learned bias, to the last bit of every score.
TEST(ZenzModelTest, LearnedBiasWithoutMatchesChangesNothing) {
  std::unique_ptr<ZenzModel> plain = LoadModel();
  if (plain == nullptr) GTEST_SKIP() << "no $MOZC_ZENZ_TEST_MODEL";
  std::unique_ptr<ZenzModel> empty = LoadModel();
  std::unique_ptr<ZenzModel> other = LoadModel();
  ASSERT_NE(empty, nullptr);
  ASSERT_NE(other, nullptr);
  empty->SetLearnedBias(
      std::make_shared<const LearnedBias>(std::vector<LearnedEntry>{}));
  other->SetLearnedBias(NameBias("ぞうさん", "象さん"));
  const char* inputs[][2] = {
      {"", "いいてんきでしたね"},
      {"昨日は", "いいてんきでしたね"},
      {"", "あゆみちゃんがわらう"},
      {"", "きかいがあれば"},
      {"", "がからのときに"},  // ReadingPrefix::Choose
  };
  for (const auto& [left, reading] : inputs) {
    const Outputs expected = RunAll(*plain, left, reading);
    ASSERT_FALSE(expected.greedy.empty()) << reading;
    EXPECT_TRUE(RunAll(*empty, left, reading) == expected) << reading;
    EXPECT_TRUE(RunAll(*other, left, reading) == expected) << reading;
  }
}

// A learned surface is written, pinned to its reading (歩 for あゆみ, not
// 歩美 for あゆみ), and the scores returned stay the model's own.
TEST(ZenzModelTest, LearnedBiasPushesItsSurface) {
  std::unique_ptr<ZenzModel> model = LoadModel();
  if (model == nullptr) GTEST_SKIP() << "no $MOZC_ZENZ_TEST_MODEL";
  constexpr char kReading[] = "あゆみちゃんがわらう";
  const double before = model->Score("", "", kReading, "歩ちゃんが笑う");
  model->SetLearnedBias(NameBias("あゆみ", "歩"));
  const ZenzModel::GreedyResult g = model->ConvertGreedy("", "", kReading);
  EXPECT_EQ(g.value.rfind("歩ちゃん", 0), 0) << g.value;
  for (const double p : g.char_probs) EXPECT_LE(p, 1.0);
  // Scoring is not biased.
  EXPECT_NEAR(model->Score("", "", kReading, "歩ちゃんが笑う"), before, 1e-3);
  // Without it again: as a model that never had it (the greedy decode the
  // product uses; the beam search is only a tool for experiments).
  model->SetLearnedBias(nullptr);
  std::unique_ptr<ZenzModel> plain = LoadModel();
  ASSERT_NE(plain, nullptr);
  EXPECT_EQ(model->ConvertGreedy("", "", kReading).value,
            plain->ConvertGreedy("", "", kReading).value);
}

// A user dictionary word applies where Mozc's conversion has it as a
// segment, and only there; the results with other segments are not
// reused (greedy and beam).
TEST(ZenzModelTest, DictionaryWordsAtMozcsSegments) {
  std::unique_ptr<ZenzModel> model = LoadModel();
  if (model == nullptr) GTEST_SKIP() << "no $MOZC_ZENZ_TEST_MODEL";
  constexpr char kReading[] = "あゆみちゃんがわらう";
  const std::vector<MozcSegment> at = {{0, "あゆみ"}, {6, "わらう"}};
  const std::vector<MozcSegment> elsewhere = {{0, "あゆ"}, {6, "わらう"}};
  model->SetLearnedBias(WordBias("あゆみ", "歩"));
  const std::string plain = model->ConvertGreedy("", "", kReading).value;
  EXPECT_EQ(plain.rfind("歩ちゃん", 0), std::string::npos) << plain;
  EXPECT_EQ(model->ConvertGreedy("", "", kReading, nullptr, at).value.rfind(
                "歩ちゃん", 0),
            0);
  EXPECT_EQ(model->ConvertGreedy("", "", kReading, nullptr, elsewhere).value,
            plain);
  EXPECT_EQ(model->ConvertGreedy("", "", kReading).value, plain);
  const std::vector<ZenzModel::Candidate> with =
      model->Convert("", "", kReading, 4, at);
  ASSERT_FALSE(with.empty());
  EXPECT_EQ(with[0].value.rfind("歩ちゃん", 0), 0) << with[0].value;
  const std::vector<ZenzModel::Candidate> without =
      model->Convert("", "", kReading, 4);
  ASSERT_FALSE(without.empty());
  EXPECT_NE(without[0].value.rfind("歩ちゃん", 0), 0) << without[0].value;
}

// A surface the bias started is written to its end (光瑠, not 光る), by
// greedy decoding and by each beam.
TEST(ZenzModelTest, LearnedBiasFinishesWhatItStarts) {
  std::unique_ptr<ZenzModel> model = LoadModel();
  if (model == nullptr) GTEST_SKIP() << "no $MOZC_ZENZ_TEST_MODEL";
  constexpr char kReading[] = "きのうひかるとえいがをみた";
  model->SetLearnedBias(NameBias("ひかる", "光瑠"));
  const ZenzModel::GreedyResult g = model->ConvertGreedy("", "", kReading);
  EXPECT_NE(g.value.find("光瑠"), std::string::npos) << g.value;
  for (const ZenzModel::Candidate& c : model->Convert("", "", kReading, 4)) {
    if (c.value.find("光") != std::string::npos) {
      EXPECT_NE(c.value.find("光瑠"), std::string::npos) << c.value;
    }
  }
}

}  // namespace
}  // namespace mozc::zenz
