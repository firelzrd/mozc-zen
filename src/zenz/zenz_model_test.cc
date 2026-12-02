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
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_join.h"
#include "base/util.h"
#include "testing/gunit.h"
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

}  // namespace
}  // namespace mozc::zenz
