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

#include "zenz/zenz_supplemental_model.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/notification.h"
#include "composer/composer.h"
#include "composer/table.h"
#include "converter/attribute.h"
#include "converter/inner_segment.h"
#include "dictionary/dictionary_token.h"
#include "live/voice_segments.h"
#include "prediction/result.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "testing/gunit.h"
#include "zen/learning/fake_user_dictionary.h"
#include "zenz/learned_bias.h"
#include "zenz/zenz_model.h"

namespace mozc::zenz {
namespace {

ConversionRequest RequestWith(const config::Config& config,
                              const commands::Request& request) {
  return ConversionRequestBuilder()
      .SetConfig(config)
      .SetRequest(request)
      .Build();
}

// A session uses zenz only with the mark ApplyZenRequest sets from the
// user's switch.
TEST(ZenzSupplementalModelTest, RequestedByTheUsersSwitch) {
  const config::Config config;
  commands::Request request;
  EXPECT_FALSE(
      ZenzSupplementalModel::Requested(RequestWith(config, request)));
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  EXPECT_TRUE(ZenzSupplementalModel::Requested(RequestWith(config, request)));
}

// While the model loads (on its own thread) zenz gives nothing: Mozc's
// results stay, no completion is asked; the creation does not wait.
TEST(ZenzSupplementalModelTest, NothingFromZenzWhileLoading) {
  absl::Notification release;
  const auto start = std::chrono::steady_clock::now();
  auto zenz = ZenzSupplementalModel::CreateLoading(
      [&release]() -> absl::StatusOr<std::unique_ptr<ZenzModel>> {
        release.WaitForNotification();
        return absl::UnavailableError("no model in this test");
      },
      ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  EXPECT_LT(std::chrono::steady_clock::now() - start,
            std::chrono::milliseconds(500));
  EXPECT_FALSE(zenz->IsAvailable());
  zenz->SetUpdateCallback([] {});  // wanted while loading: no worker yet

  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  const ConversionRequest conversion =
      RequestWith(config::Config(), request);
  std::vector<prediction::Result> results(1);
  results[0].key = "かな";
  results[0].value = "仮名";
  zenz->PostCorrect(conversion, results);
  ASSERT_EQ(results.size(), 1);
  EXPECT_EQ(results[0].value, "仮名");
  EXPECT_FALSE(zenz->LiveDisplay(conversion, results[0], true).has_value());
  EXPECT_FALSE(zenz->LiveConvert(conversion, results[0]).has_value());
  bool answered = false;
  zenz->RequestCompletion("", "かな", "かな",
                          [&answered](ZenzSupplementalModel::Completion) {
                            answered = true;
                          });
  release.Notify();
  zenz.reset();  // joins the loader
  EXPECT_FALSE(answered);
}

// Destroyed while still loading: waits for the load and starts nothing.
TEST(ZenzSupplementalModelTest, DestroyedWhileLoading) {
  bool loaded = false;
  auto zenz = ZenzSupplementalModel::CreateLoading(
      [&loaded]() -> absl::StatusOr<std::unique_ptr<ZenzModel>> {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        loaded = true;
        return std::unique_ptr<ZenzModel>();  // none: stays unavailable
      },
      ZenzSupplementalModel::Options());
  zenz->SetUpdateCallback([] {});
  zenz.reset();
  EXPECT_TRUE(loaded);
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

// Mozc's conversion of あゆみちゃんがわらう: あゆみちゃんが|笑う, with the
// first segment's content word `content_key` (あゆみ, or all of
// あゆみちゃん).
prediction::Result AyumiBase(absl::string_view content_key) {
  prediction::Result base;
  base.key = "あゆみちゃんがわらう";
  base.value = "あゆみちゃんが笑う";
  base.inner_segment_boundary =
      converter::InnerSegmentBoundaryBuilder()
          .Add(std::string("あゆみちゃんが").size(),
               std::string("あゆみちゃんが").size(), content_key.size(),
               content_key.size())
          .Add(std::string("わらう").size(), std::string("笑う").size(),
               std::string("わらう").size(), std::string("笑う").size())
          .Build(base.key, base.value);
  return base;
}

// The zenz models to test with: MOZC_ZENZ_TEST_MODELS (paths separated by
// ':'), else MOZC_ZENZ_TEST_MODEL. A learning test runs on every model in
// use (xsmall and small): they differ in how sure they are.
std::vector<std::string> TestModels() {
  std::vector<std::string> models;
  const char* many = std::getenv("MOZC_ZENZ_TEST_MODELS");
  const char* one = std::getenv("MOZC_ZENZ_TEST_MODEL");
  std::string list = many != nullptr && *many != '\0' ? many
                     : one != nullptr ? one : "";
  for (absl::string_view path : absl::StrSplit(list, ':', absl::SkipEmpty())) {
    models.emplace_back(path);
  }
  return models;
}

// A correction learned: 今 -> いま (nothing after it in the text typed so
// far, or なんじ？ after it), where zenz would write 今.
std::shared_ptr<const LearnedBias> ImaBias(std::string right,
                                           uint32_t count = 1) {
  LearnedEntry e;
  e.reading = "いま";
  e.original = "今";
  e.surface = "いま";
  e.kind = LearnedKind::kOrthographic;
  e.triggered = true;
  LearnedContext c;
  c.right = std::move(right);
  c.right_end = c.right.empty();
  c.count = count;
  e.contexts.push_back(std::move(c));
  return std::make_shared<const LearnedBias>(std::vector<LearnedEntry>{e});
}

// Mozc's conversion of いまなんじ？ as `segments` (readings, surfaces).
prediction::Result NanjiBase(
    const std::vector<std::pair<std::string, std::string>>& segments) {
  prediction::Result base;
  converter::InnerSegmentBoundaryBuilder builder;
  for (const auto& [key, value] : segments) {
    base.key += key;
    base.value += value;
    builder.Add(key.size(), value.size(), key.size(), value.size());
  }
  base.inner_segment_boundary = builder.Build(base.key, base.value);
  return base;
}

// With a real model: a learned span that zenz alone would not write is
// shown as the learned entry made it, not given up for its reading by the
// confidence gate (zenz_learning.md §6): 今何時？ corrected to いま何時？.
void ALearnedSpanSurvivesTheConfidenceGate(const std::string& path) {
  std::cout << "MODEL " << path << "\n";
  ZenzModel::Options model_options;
  model_options.n_threads = 4;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  const ConversionRequest conversion = RequestWith(config::Config(), request);
  const std::vector<std::vector<std::pair<std::string, std::string>>> bases = {
      {{"いまなんじ？", "今何時？"}},
      {{"いま", "今"}, {"なんじ？", "何時？"}},
      {{"いま", "今"}, {"なんじ", "何時"}, {"？", "？"}}};
  // Without the learned entry: zenz's own.
  zenz->SetLearnedBias(nullptr);
  for (const auto& segments : bases) {
    const std::optional<prediction::Result> r =
        zenz->LiveConvert(conversion, NanjiBase(segments));
    ASSERT_TRUE(r.has_value());
    std::cout << "plain " << segments.size() << ": " << r->value << "\n";
  }
  for (const std::string right : {"なんじ？", ""}) {
    zenz->SetLearnedBias(ImaBias(right));
    for (const auto& segments : bases) {
      const std::optional<prediction::Result> r =
          zenz->LiveConvert(conversion, NanjiBase(segments));
      ASSERT_TRUE(r.has_value());
      std::cout << "learned right=" << right << " segments="
                << segments.size() << ": " << r->value << "\n";
      if (right.empty()) continue;  // an end context does not match here
      EXPECT_EQ(r->value, "いま何時？") << segments.size();
    }
  }
}

// With a real model: the live display (the suggestion, gated by the
// confidence of its spans) of いまなんじ？ after 今何時？ was corrected to
// いま何時？: Mozc's conversion as one segment or as several, the learned
// span is shown, not its reading (いまなんじ？).
void ALearnedSpanIsShownByTheLiveDisplay(const std::string& path) {
  std::cout << "MODEL " << path << "\n";
  ZenzModel::Options model_options;
  model_options.n_threads = 4;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  commands::Request request;
  request.set_enable_live_conversion(true);
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  const std::vector<std::vector<std::pair<std::string, std::string>>> bases = {
      {{"いまなんじ？", "今何時？"}},
      {{"いま", "今"}, {"なんじ？", "何時？"}},
      {{"いま", "今"}, {"なんじ", "何時"}, {"？", "？"}}};
  // The first result of PostCorrect: the live display (suggestion: the
  // greedy decode gated by the span's confidence; prediction: the greedy
  // decode). A new table clears what was decoded, as ZenzSwitcher does.
  auto shown = [&](ConversionRequest::RequestType type,
                   const std::vector<std::pair<std::string, std::string>>&
                       segments,
                   const std::string& key) {
    const ConversionRequest conversion = ConversionRequestBuilder()
                                             .SetConfig(config::Config())
                                             .SetRequest(request)
                                             .SetRequestType(type)
                                             .SetKey(key)
                                             .Build();
    prediction::Result mozc = NanjiBase(segments);
    mozc.attributes |= converter::Attribute::REALTIME_TOP;
    std::vector<prediction::Result> results = {mozc};
    zenz->PostCorrect(conversion, results);
    return results.empty() ? std::string("(none)") : results.front().value;
  };
  for (const auto type :
       {ConversionRequest::SUGGESTION, ConversionRequest::PREDICTION}) {
    zenz->SetLearnedBias(nullptr);
    zenz->ClearCache();
    for (const auto& segments : bases) {
      std::cout << "type " << type << " plain segments=" << segments.size()
                << ": " << shown(type, segments, "いまなんじ？") << "\n";
    }
    zenz->SetLearnedBias(ImaBias("なんじ？"));
    zenz->ClearCache();
    for (const auto& segments : bases) {
      const std::string value = shown(type, segments, "いまなんじ？");
      std::cout << "type " << type << " learned segments=" << segments.size()
                << ": " << value << "\n";
      EXPECT_EQ(value, "いま何時？") << type << " " << segments.size();
    }
    // Controls: the same entry on other input; another entry on this one
    // (nothing learned applies: zenz's own, gated as before).
    std::cout << "type " << type << " control いまから: "
              << shown(type, {{"いまから", "今から"}}, "いまから") << "\n";
    std::cout << "type " << type << " control ねこは: "
              << shown(type, {{"ねこは", "猫は"}}, "ねこは") << "\n";
    zenz->SetLearnedBias(NameBias("あゆみ", "歩"));
    zenz->ClearCache();
    for (const auto& segments : bases) {
      EXPECT_EQ(shown(type, segments, "いまなんじ？"), "今何時？") << type;
    }
  }
}

// With a real model: the live display of いまなんじ？ as the engine asks for
// it: the query has the question mark half-width (?), the preedit shows it
// full-width (？); the learned span is shown with it as without it.
void ALearnedSpanIsShownBeforeAQuestionMark(const std::string& path) {
  std::cout << "MODEL " << path << "\n";
  ZenzModel::Options model_options;
  model_options.n_threads = 4;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  commands::Request request;
  request.set_enable_live_conversion(true);
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  struct Input {
    const char* preedit;  // as shown
    const char* query;    // as asked for
    const char* mozc;     // Mozc's conversion of the query
    const char* expected;
  };
  const Input inputs[] = {
      {"いまなんじ", "いまなんじ", "今何時", "いま何時"},
      {"いまなんじ？", "いまなんじ?", "今何時?", "いま何時？"},
      {"いまなんじ？", "いまなんじ？", "今何時？", "いま何時？"},
  };
  zenz->SetLearnedBias(ImaBias("なんじ？"));
  for (const auto type :
       {ConversionRequest::SUGGESTION, ConversionRequest::PREDICTION}) {
    for (const Input& in : inputs) {
      composer::Composer composer;
      composer.InsertCharacterPreedit(in.preedit);
      const ConversionRequest conversion = ConversionRequestBuilder()
                                               .SetComposerData(
                                                   composer.CreateComposerData())
                                               .SetConfig(config::Config())
                                               .SetRequest(request)
                                               .SetRequestType(type)
                                               .SetKey(in.query)
                                               .Build();
      prediction::Result mozc = NanjiBase({{in.query, in.mozc}});
      mozc.attributes |= converter::Attribute::REALTIME_TOP;
      std::vector<prediction::Result> results = {mozc};
      zenz->PostCorrect(conversion, results);
      ASSERT_FALSE(results.empty());
      std::cout << "type " << type << " " << in.query << ": "
                << results.front().value << " (" << results.size() << ")\n";
      EXPECT_EQ(results.front().value, in.expected) << type << " " << in.query;
    }
  }
}

// With a real model: the gap measured sizes the bonus (zenz_learning.md §5).
// 今何時？ corrected to いま何時？: the gap is measured with the model, a
// learned entry carrying it wins where it was made, and the characters after
// it are not disturbed (いまなん時？ is not what the correction changes).
void TheGapSizesTheBonus(const std::string& path) {
  std::cout << "MODEL " << path << "\n";
  ZenzModel::Options model_options;
  model_options.n_threads = 4;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  const ConversionRequest conversion = RequestWith(config::Config(), request);
  const struct {
    const char* reading;
    const char* original;
    const char* corrected;
  } cases[] = {{"いまなんじ？", "今何時？", "いま何時？"},
               {"いまなんじ", "今何時", "いま何時"},
               {"いま", "今", "いま"},
               {"いまやってます", "今やってます", "いまやってます"},
               {"いまから", "今から", "いまから"},
               {"ほうきぼしがみえた", "箒星が見えた", "ほうき星が見えた"},
               {"きのしたさんです", "木下さんです", "樹下さんです"},
               {"あゆみちゃん", "歩ちゃん", "亜由美ちゃん"},
               {"かいしゃのよていです", "会社の予定です", "回社の予定です"}};
  uint64_t model = 0;
  for (const auto& c : cases) {
    const std::optional<ZenzSupplementalModel::GapMeasure> m =
        zenz->MeasureGap("", c.reading, c.original, c.corrected);
    ASSERT_TRUE(m.has_value()) << c.reading;
    EXPECT_NE(m->model, 0);
    model = m->model;
    std::cout << "gap " << c.reading << " " << c.original << " -> "
              << c.corrected << ": " << m->gap << "\n";
  }
  // The same model gives the same identity.
  EXPECT_EQ(zenz->MeasureGap("", "いま", "今", "いま")->model, model);

  // An entry with the gap measured of 今何時？ -> いま何時？ wins there.
  const auto gap = zenz->MeasureGap("", "いまなんじ？", "今何時？", "いま何時？");
  ASSERT_TRUE(gap.has_value());
  LearnedEntry e;
  e.reading = "いま";
  e.original = "今";
  e.surface = "いま";
  e.kind = LearnedKind::kOrthographic;
  e.triggered = true;
  LearnedContext c;
  c.right = "なんじ？";
  c.gap = gap->gap;
  c.gap_model = gap->model;
  e.contexts.push_back(c);
  zenz->SetLearnedBias(
      std::make_shared<const LearnedBias>(std::vector<LearnedEntry>{e}));
  const std::vector<std::pair<std::string, std::string>> segments = {
      {"いまなんじ？", "今何時？"}};
  const std::optional<prediction::Result> r =
      zenz->LiveConvert(conversion, NanjiBase(segments));
  ASSERT_TRUE(r.has_value());
  std::cout << "with the gap " << gap->gap << ": " << r->value << "\n";
  EXPECT_EQ(r->value, "いま何時？");
  // Another model's gap is not used: the least bonus, as before.
  e.contexts[0].gap_model = gap->model + 1;
  zenz->SetLearnedBias(
      std::make_shared<const LearnedBias>(std::vector<LearnedEntry>{e}));
  const std::optional<prediction::Result> least =
      zenz->LiveConvert(conversion, NanjiBase(segments));
  ASSERT_TRUE(least.has_value());
  std::cout << "with the least bonus: " << least->value << "\n";

  // A large gap (木下 -> 樹下, which zenz finds far less probable): the least
  // bonus does not turn the output, the bonus the gap sizes does.
  const auto large = zenz->MeasureGap("", "きのしたさんです", "木下さんです",
                                      "樹下さんです");
  ASSERT_TRUE(large.has_value());
  EXPECT_GT(large->gap, 4.0);
  LearnedEntry kinoshita;
  kinoshita.reading = "きのした";
  kinoshita.original = "木下";
  kinoshita.surface = "樹下";
  kinoshita.kind = LearnedKind::kHomophone;
  kinoshita.triggered = true;
  LearnedContext after;
  after.right = "さんです";
  kinoshita.contexts.push_back(after);
  const std::vector<std::pair<std::string, std::string>> kinoshita_base = {
      {"きのしたさんです", "木下さんです"}};
  zenz->SetLearnedBias(std::make_shared<const LearnedBias>(
      std::vector<LearnedEntry>{kinoshita}));
  const auto without = zenz->LiveConvert(conversion, NanjiBase(kinoshita_base));
  ASSERT_TRUE(without.has_value());
  std::cout << "large gap " << large->gap << ", the least bonus: "
            << without->value << "\n";
  kinoshita.contexts[0].gap = large->gap;
  kinoshita.contexts[0].gap_model = large->model;
  zenz->SetLearnedBias(std::make_shared<const LearnedBias>(
      std::vector<LearnedEntry>{kinoshita}));
  const auto sized = zenz->LiveConvert(conversion, NanjiBase(kinoshita_base));
  ASSERT_TRUE(sized.has_value());
  std::cout << "large gap " << large->gap << ", sized by it: " << sized->value
            << "\n";
  EXPECT_EQ(sized->value, "樹下さんです");
}

TEST(ZenzSupplementalModelTest, TheGapSizesTheBonus) {
  const std::vector<std::string> models = TestModels();
  if (models.empty()) GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL(S)";
  for (const std::string& model : models) {
    SCOPED_TRACE(model);
    TheGapSizesTheBonus(model);
  }
}

TEST(ZenzSupplementalModelTest, ALearnedSpanSurvivesTheConfidenceGate) {
  const std::vector<std::string> models = TestModels();
  if (models.empty()) GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL(S)";
  for (const std::string& model : models) {
    SCOPED_TRACE(model);
    ALearnedSpanSurvivesTheConfidenceGate(model);
  }
}

TEST(ZenzSupplementalModelTest, ALearnedSpanIsShownByTheLiveDisplay) {
  const std::vector<std::string> models = TestModels();
  if (models.empty()) GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL(S)";
  for (const std::string& model : models) {
    SCOPED_TRACE(model);
    ALearnedSpanIsShownByTheLiveDisplay(model);
  }
}

// With a real model: Space's list (prediction) and the conversion are the
// greedy conversion first, then Mozc's results; no beam search runs
// (candidate_lists.md §2).
void SpaceListsTheGreedyConversionWithoutBeam(const std::string& path) {
  ZenzModel::Options model_options;
  model_options.n_threads = 4;
  absl::StatusOr<std::unique_ptr<ZenzModel>> model =
      ZenzModel::Create(path, model_options);
  ASSERT_TRUE(model.ok()) << model.status();
  ZenzModel* raw = model->get();
  ZenzSupplementalModel zenz(*std::move(model),
                             ZenzSupplementalModel::Options());
  commands::Request request;
  request.set_enable_live_conversion(true);
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  const int before = raw->BeamSearchesForTest();
  for (const auto type :
       {ConversionRequest::PREDICTION, ConversionRequest::CONVERSION}) {
    const ConversionRequest conversion = ConversionRequestBuilder()
                                             .SetConfig(config::Config())
                                             .SetRequest(request)
                                             .SetRequestType(type)
                                             .SetKey("いまなんじ？")
                                             .Build();
    prediction::Result mozc = NanjiBase({{"いま", "今"}, {"なんじ？", "何時？"}});
    mozc.attributes |= converter::Attribute::REALTIME_TOP;
    prediction::Result other =
        NanjiBase({{"いま", "居間"}, {"なんじ？", "何時？"}});
    std::vector<prediction::Result> results = {mozc, other};
    zenz.PostCorrect(conversion, results);
    ASSERT_GE(results.size(), 2) << type;
    EXPECT_TRUE(results.front().attributes &
                converter::Attribute::SUPPLEMENTAL_MODEL)
        << type;
    // Mozc's results follow, each once.
    EXPECT_EQ(std::count_if(results.begin(), results.end(),
                            [](const prediction::Result& r) {
                              return r.value == "居間何時？";
                            }),
              1)
        << type;
  }
  EXPECT_EQ(raw->BeamSearchesForTest(), before);
}

TEST(ZenzSupplementalModelTest, SpaceListsTheGreedyConversionWithoutBeam) {
  const std::vector<std::string> models = TestModels();
  if (models.empty()) GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL(S)";
  for (const std::string& model : models) {
    SCOPED_TRACE(model);
    SpaceListsTheGreedyConversionWithoutBeam(model);
  }
}

TEST(ZenzSupplementalModelTest, ALearnedSpanIsShownBeforeAQuestionMark) {
  const std::vector<std::string> models = TestModels();
  if (models.empty()) GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL(S)";
  for (const std::string& model : models) {
    SCOPED_TRACE(model);
    ALearnedSpanIsShownBeforeAQuestionMark(model);
  }
}

// With a real model: the conflict of the user's corrections of いま (今 ->
// いま at the end and before なんじ？, いま -> 今 before やってます): each
// is shown where it was made, in the live display, and いまから is zenz's.
void ConflictingCorrectionsOfIma(const std::string& path) {
  std::cout << "MODEL " << path << "\n";
  ZenzModel::Options model_options;
  model_options.n_threads = 4;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  LearnedEntry to_kana;
  to_kana.reading = "いま";
  to_kana.original = "今";
  to_kana.surface = "いま";
  to_kana.kind = LearnedKind::kOrthographic;
  to_kana.triggered = true;
  LearnedContext end;
  end.right_end = true;
  LearnedContext nanji;
  nanji.right = "なんじ？";
  to_kana.contexts = {end, nanji};
  LearnedEntry to_kanji;
  to_kanji.reading = "いま";
  to_kanji.original = "いま";
  to_kanji.surface = "今";
  to_kanji.kind = LearnedKind::kOrthographic;
  to_kanji.triggered = true;
  LearnedContext yatte;
  yatte.right = "やってます";
  to_kanji.contexts = {yatte};
  zenz->SetLearnedBias(std::make_shared<const LearnedBias>(
      std::vector<LearnedEntry>{to_kana, to_kanji}));
  commands::Request request;
  request.set_enable_live_conversion(true);
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  struct Case {
    const char* query;
    const char* mozc;
    const char* expected;
  };
  const Case cases[] = {
      {"いま", "今", "いま"},
      {"いまなんじ？", "今何時？", "いま何時？"},
      {"いまやってます", "今やってます", "今やってます"},
      {"いまから", "今から", "今から"},
  };
  for (const Case& c : cases) {
    const ConversionRequest conversion =
        ConversionRequestBuilder()
            .SetConfig(config::Config())
            .SetRequest(request)
            .SetRequestType(ConversionRequest::SUGGESTION)
            .SetKey(c.query)
            .Build();
    prediction::Result mozc = NanjiBase({{c.query, c.mozc}});
    mozc.attributes |= converter::Attribute::REALTIME_TOP;
    std::vector<prediction::Result> results = {mozc};
    zenz->PostCorrect(conversion, results);
    ASSERT_FALSE(results.empty());
    std::cout << "conflict " << c.query << ": " << results.front().value
              << "\n";
    EXPECT_EQ(results.front().value, c.expected) << c.query;
  }
}

TEST(ZenzSupplementalModelTest, ConflictingCorrectionsOfImaAreShownWhereMade) {
  const std::vector<std::string> models = TestModels();
  if (models.empty()) GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL(S)";
  for (const std::string& model : models) {
    SCOPED_TRACE(model);
    ConflictingCorrectionsOfIma(model);
  }
}

TEST(ZenzSupplementalModelTest, MozcSegments) {
  EXPECT_EQ(ZenzSupplementalModel::MozcSegments(AyumiBase("あゆみ")),
            (std::vector<MozcSegment>{{0, "あゆみ"}, {7, "わらう"}}));
  // No boundaries: one segment, the whole.
  prediction::Result single;
  single.key = "あゆみ";
  single.value = "歩美";
  EXPECT_EQ(ZenzSupplementalModel::MozcSegments(single),
            (std::vector<MozcSegment>{{0, "あゆみ"}}));
}

// The user words KeepUserWords puts back: where Mozc's conversion has one
// as a segment's content word, but not one of low priority (§7.5).
TEST(ZenzSupplementalModelTest, UserWordSpansLeaveOutLowPriority) {
  using dictionary::Token;
  prediction::Result base;
  base.key = "あゆみちゃんがわらう";
  base.value = "歩美ちゃんが笑う";
  base.inner_segment_boundary =
      converter::InnerSegmentBoundaryBuilder()
          .Add(std::string("あゆみちゃんが").size(),
               std::string("歩美ちゃんが").size(),
               std::string("あゆみ").size(), std::string("歩美").size())
          .Add(std::string("わらう").size(), std::string("笑う").size(),
               std::string("わらう").size(), std::string("笑う").size())
          .Build(base.key, base.value);
  auto word = [](Token::AttributesBitfield priority) {
    return Token("あゆみ", "歩美", 0, 1, 1, Token::USER_DICTIONARY | priority);
  };
  ZenzSupplementalModel zenz(nullptr, ZenzSupplementalModel::Options());
  zen::FakeUserDictionary user_dictionary;
  zenz.SetDictionaries(&user_dictionary, nullptr);
  for (const Token::AttributesBitfield priority :
       {Token::NONE, Token::USER_PRIORITY_HIGH}) {
    user_dictionary.SetWords({word(priority)});
    const std::vector<composer::SpokenSpan> spans = zenz.UserWordSpans(base);
    ASSERT_EQ(spans.size(), 1);
    EXPECT_EQ(spans[0].start, 0);
    EXPECT_EQ(spans[0].reading, "あゆみ");
    EXPECT_EQ(spans[0].value, "歩美");
  }
  user_dictionary.SetWords({word(Token::USER_PRIORITY_LOW)});
  EXPECT_TRUE(zenz.UserWordSpans(base).empty());
  // The same word of low and of medium priority: kept.
  user_dictionary.SetWords({word(Token::USER_PRIORITY_LOW), word(Token::NONE)});
  EXPECT_EQ(zenz.UserWordSpans(base).size(), 1);
}

// A result of `key` with the segments `pieces` (key/value pairs).
prediction::Result Segmented(
    const std::vector<std::pair<std::string, std::string>>& pieces,
    uint32_t attributes = 0) {
  prediction::Result r;
  converter::InnerSegmentBoundaryBuilder builder;
  for (const auto& [key, value] : pieces) {
    r.key += key;
    r.value += value;
    builder.Add(key.size(), value.size(), key.size(), value.size());
  }
  r.inner_segment_boundary = builder.Build(r.key, r.value);
  r.attributes |= attributes;
  return r;
}

// What Mozc suggests for にゅーらるねっとわーく: its conversion of the
// reading (REALTIME_TOP) as one word, and a realtime result that cuts the
// unknown tail into characters.
std::vector<prediction::Result> NeuralNetworkResults() {
  return {
      Segmented({{"にゅーらるねっと", "ニューラルネット"},
                 {"わ", "わ"},
                 {"ー", "ー"},
                 {"く", "句"}}),
      Segmented({{"にゅーらるねっとわーく", "ニューラルネットワーク"}},
                converter::Attribute::REALTIME_TOP),
      Segmented({{"にゅーらるねっとわーくの", "ニューラルネットワークの"}}),
  };
}

// The spans of a suggestion (the blocks of the live display) are Mozc's
// conversion of the reading, not a realtime result cut into characters.
TEST(ZenzSupplementalModelTest, SuggestionBaseIsMozcsConversion) {
  ZenzSupplementalModel zenz(nullptr, ZenzSupplementalModel::Options());
  const std::vector<prediction::Result> results = NeuralNetworkResults();
  EXPECT_EQ(zenz.SuggestionBase(results, "にゅーらるねっとわーく"),
            &results[1]);
  // Left out of the results by the filter (a cheaper result of the same
  // value): Mozc's conversion as the predictor passes it.
  std::vector<prediction::Result> filtered = results;
  const prediction::Result conversion = filtered[1];
  filtered.erase(filtered.begin() + 1);
  EXPECT_EQ(zenz.SuggestionBase(filtered, "にゅーらるねっとわーく", &conversion),
            &conversion);
  // Never a result for having several segments: without Mozc's conversion,
  // none (nothing is post-corrected).
  EXPECT_EQ(zenz.SuggestionBase(filtered, "にゅーらるねっとわーく"), nullptr);
  // Mozc's conversion of another key is not this key's.
  EXPECT_EQ(zenz.SuggestionBase(filtered, "にゅーらる", &conversion), nullptr);
  // None for the reading.
  EXPECT_EQ(zenz.SuggestionBase(results, "にゅーらる"), nullptr);
}

// A registered word for the whole reading (Mozc's first one) is the base,
// even before Mozc's conversion.
TEST(ZenzSupplementalModelTest, SuggestionBaseKeepsUserWords) {
  using dictionary::Token;
  ZenzSupplementalModel zenz(nullptr, ZenzSupplementalModel::Options());
  zen::FakeUserDictionary user_dictionary;
  zenz.SetDictionaries(&user_dictionary, nullptr);
  user_dictionary.SetWords({Token("にゅーらるねっとわーく", "NN", 0, 1, 1,
                                  Token::USER_DICTIONARY)});
  const std::vector<prediction::Result> results = {
      Segmented({{"にゅーらるねっとわーく", "NN"}}),
      Segmented({{"にゅーらるねっとわーく", "ニューラルネットワーク"}},
                converter::Attribute::REALTIME_TOP),
  };
  EXPECT_EQ(zenz.SuggestionBase(results, "にゅーらるねっとわーく"),
            &results[0]);
}

// With a real model: the live suggestion of にゅーらるねっとわーく (and of
// にゅーらる) is aligned to Mozc's conversion, so its blocks are words, not
// characters (ニューラルネット|ワ|ー|ク, ニ|ュ|ー|ラル were shown).
TEST(ZenzSupplementalModelTest, SuggestionBlocksAreNotCharacters) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  commands::Request request;
  request.set_enable_live_conversion(true);
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  auto blocks = [](const prediction::Result& result) {
    std::vector<std::string> out;
    for (const auto& segment : result.inner_segments()) {
      out.emplace_back(segment.GetKey());
    }
    return out;
  };
  const std::vector<std::pair<std::string, std::vector<prediction::Result>>>
      cases = {
          {"にゅーらるねっとわーく", NeuralNetworkResults()},
          {"にゅーらる",
           {Segmented({{"に", "に"},
                       {"ゅ", "ゅ"},
                       {"ー", "ー"},
                       {"らる", "らる"}}),
            Segmented({{"にゅーらる", "ニューラル"}},
                      converter::Attribute::REALTIME_TOP)}},
      };
  for (const auto& [key, mozc] : cases) {
    const ConversionRequest suggestion =
        ConversionRequestBuilder()
            .SetConfig(config::Config())
            .SetRequest(request)
            .SetRequestType(ConversionRequest::SUGGESTION)
            .SetKey(key)
            .Build();
    std::vector<prediction::Result> results = mozc;
    zenz->PostCorrect(suggestion, results);
    ASSERT_FALSE(results.empty());
    const prediction::Result& shown = results.front();
    ASSERT_TRUE(shown.attributes & converter::Attribute::SUPPLEMENTAL_MODEL)
        << key;
    EXPECT_EQ(blocks(shown), std::vector<std::string>{key}) << shown.value;
  }
}

TEST(ZenzSupplementalModelTest, KeepsTheLearnedBias) {
  ZenzSupplementalModel zenz(nullptr, ZenzSupplementalModel::Options());
  EXPECT_EQ(zenz.learned_bias(), nullptr);
  const std::shared_ptr<const LearnedBias> bias = NameBias("あゆみ", "歩");
  zenz.SetLearnedBias(bias);
  EXPECT_EQ(zenz.learned_bias(), bias);
  zenz.SetLearnedBias(nullptr);
  EXPECT_EQ(zenz.learned_bias(), nullptr);
}

// With a real model: a learned bias set while the model loads is the one
// it decodes with once loaded.
TEST(ZenzSupplementalModelTest, TheLearnedBiasSetWhileLoading) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  absl::Notification release;
  auto zenz = ZenzSupplementalModel::CreateLoading(
      [&release, model_path = std::string(path)]() {
        release.WaitForNotification();
        ZenzModel::Options model_options;
        model_options.n_threads = 2;
        return ZenzModel::Create(model_path, model_options);
      },
      ZenzSupplementalModel::Options());
  zenz->SetLearnedBias(NameBias("あゆみ", "歩"));
  release.Notify();
  for (int i = 0; i < 600 && !zenz->IsAvailable(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  ASSERT_TRUE(zenz->IsAvailable());
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  const ConversionRequest conversion = RequestWith(config::Config(), request);
  prediction::Result base;
  base.key = "あゆみちゃんがわらう";
  base.value = base.key;
  const std::optional<prediction::Result> live =
      zenz->LiveConvert(conversion, base);
  ASSERT_TRUE(live.has_value());
  EXPECT_EQ(live->value.rfind("歩ちゃん", 0), 0) << live->value;
}

// With a real model: a user dictionary word applies where Mozc's conversion
// (the base) has a segment of its reading, and not where its segment is
// another word; the results are not mixed up between the two.
TEST(ZenzSupplementalModelTest, DictionaryWordsAtTheBasesSegments) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  zenz->SetLearnedBias(WordBias("あゆみ", "歩"));
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  const ConversionRequest conversion = RequestWith(config::Config(), request);
  for (int i = 0; i < 2; ++i) {
    const std::optional<prediction::Result> word =
        zenz->LiveConvert(conversion, AyumiBase("あゆみ"));
    ASSERT_TRUE(word.has_value());
    EXPECT_EQ(word->value.rfind("歩ちゃん", 0), 0) << word->value;
    const std::optional<prediction::Result> other =
        zenz->LiveConvert(conversion, AyumiBase("あゆみちゃん"));
    ASSERT_TRUE(other.has_value());
    EXPECT_NE(other->value.rfind("歩ちゃん", 0), 0) << other->value;
  }
}

// With a real model: a keystroke never waits for the model. A reading
// without a result to show is decoded in the background only, and Mozc's
// conversion is shown meanwhile; the model's comes once it is done.
TEST(ZenzSupplementalModelTest, AKeystrokeNeverWaitsForTheModel) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  zenz->SetUpdateCallback([] {});
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  // Mozc's conversion, one the model would not write.
  const std::vector<std::pair<std::string, std::string>> segments = {
      {"きょうは", "今日破"}, {"いいてんき", "いい天気"}, {"です", "です"}};
  const std::string key = "きょうはいいてんきです";
  auto typed = [&] {
    const ConversionRequest conversion =
        ConversionRequestBuilder()
            .SetConfig(config::Config())
            .SetRequest(request)
            .SetRequestType(ConversionRequest::SUGGESTION)
            .SetKey(key)
            .Build();
    prediction::Result mozc = NanjiBase(segments);
    mozc.attributes |= converter::Attribute::REALTIME_TOP;
    std::vector<prediction::Result> results = {mozc};
    zenz->PostCorrect(conversion, results);
    return results.empty() ? std::string("(none)") : results.front().value;
  };
  EXPECT_EQ(typed(), "今日破いい天気です");
  std::string later = "今日破いい天気です";
  for (int i = 0; i < 600 && later == "今日破いい天気です"; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    later = typed();
  }
  EXPECT_NE(later, "今日破いい天気です");
}

// With a real model: the interim shown after a keystroke (the last result
// plus the new kana) is replaced by the decode of the whole reading even if
// the client asks again and again while it runs (a refresh every 40 ms on
// Windows, every update on fcitx5): asking again does not stop and restart
// the very decode it waits for.
TEST(ZenzSupplementalModelTest, AskingAgainDoesNotStopTheDecode) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  zenz->SetUpdateCallback([] {});
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  auto typed = [&](const std::vector<std::pair<std::string, std::string>>&
                       segments) {
    std::string key;
    for (const auto& [reading, value] : segments) key += reading;
    const ConversionRequest conversion =
        ConversionRequestBuilder()
            .SetConfig(config::Config())
            .SetRequest(request)
            .SetRequestType(ConversionRequest::SUGGESTION)
            .SetKey(key)
            .Build();
    prediction::Result mozc = NanjiBase(segments);
    mozc.attributes |= converter::Attribute::REALTIME_TOP;
    std::vector<prediction::Result> results = {mozc};
    zenz->PostCorrect(conversion, results);
    return results.empty() ? std::string("(none)") : results.front().value;
  };
  // The start, decoded (Mozc's own conversion, one the model would not
  // write, until then).
  const std::vector<std::pair<std::string, std::string>> start = {
      {"きょうは", "今日破"}};
  std::string shown = typed(start);
  for (int i = 0; i < 600 && shown == "今日破"; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    shown = typed(start);
  }
  ASSERT_EQ(shown, "今日は");
  // Typed on: the interim (the new part in kana) at once, and asked for
  // every millisecond after that.
  const std::vector<std::pair<std::string, std::string>> whole = {
      {"きょうは", "今日破"},
      {"いいてんきなので", "いい天気なので"},
      {"さんぽにいきます", "散歩に行きます"}};
  const std::string interim = typed(whole);
  EXPECT_EQ(interim, "今日はいいてんきなのでさんぽにいきます");
  shown = interim;
  for (int i = 0; i < 30000 && shown == interim; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    shown = typed(whole);
  }
  EXPECT_EQ(shown, "今日はいい天気なので散歩に行きます");
}

// With a real model: Space right after a keystroke, whose decode is still in
// the background, gives that decode's own result (waited for, not decoded a
// second time, never the interim display): the same as the live display
// once it is done, and as Space then.
TEST(ZenzSupplementalModelTest, SpaceWaitsForTheKeystrokesDecode) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  zenz->SetUpdateCallback([] {});
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  const std::vector<std::pair<std::string, std::string>> segments = {
      {"きょうは", "今日は"}, {"いいてんき", "いい天気"}, {"です", "です"}};
  const std::string key = "きょうはいいてんきです";
  auto space = [&] {
    const ConversionRequest conversion =
        ConversionRequestBuilder()
            .SetConfig(config::Config())
            .SetRequest(request)
            .SetRequestType(ConversionRequest::PREDICTION)
            .SetKey(key)
            .Build();
    prediction::Result mozc = NanjiBase(segments);
    mozc.attributes |= converter::Attribute::REALTIME_TOP;
    std::vector<prediction::Result> results = {mozc};
    zenz->PostCorrect(conversion, results);
    return results.empty() ? std::string("(none)") : results.front().value;
  };
  const ConversionRequest typing = RequestWith(config::Config(), request);
  // The keystroke: decoded in the background only.
  zenz->LiveDisplay(typing, NanjiBase(segments), /*start=*/true);
  const std::string at_once = space();
  std::optional<prediction::Result> shown;
  for (int i = 0; i < 600 && !shown.has_value(); ++i) {
    shown = zenz->LiveDisplay(typing, NanjiBase(segments), /*start=*/false);
    if (!shown.has_value()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }
  ASSERT_TRUE(shown.has_value());
  EXPECT_EQ(at_once, shown->value);
  EXPECT_EQ(space(), at_once);
}

// With a real model: a voice result's blocks are shown as they are, each a
// span of its own, not the model's (voice_segments.md V6), in the live
// display (without waiting) and the conversion; the model converts what is
// typed around them, and the learned bias does not touch them either.
TEST(ZenzSupplementalModelTest, VoiceBlocksAsTheyAre) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  zenz->SetUpdateCallback([] {});
  zenz->SetLearnedBias(WordBias("あゆみ", "歩"));
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  composer::ComposerData data = composer::Composer().CreateComposerData();
  composer::SpokenSpan spoken{0, "あゆみちゃんが", "あゆみちゃんが"};
  spoken.segments = {
      {"あゆみ", "亜由美", "あゆみ", live::VoiceSegment::Kind::kWord},
      {"ちゃんが", "ちゃんが", "ちゃんが"}};
  data.set_spoken_spans({spoken});
  const ConversionRequest conversion = ConversionRequestBuilder()
                                           .SetComposerData(std::move(data))
                                           .SetConfig(config::Config())
                                           .SetRequest(request)
                                           .Build();
  auto spans = [](const prediction::Result& result) {
    std::string out;
    for (const auto& segment : result.inner_segments()) {
      if (!out.empty()) out += "|";
      out += std::string(segment.GetValue());
    }
    return out;
  };
  const std::optional<prediction::Result> converted =
      zenz->LiveConvert(conversion, AyumiBase("あゆみ"));
  ASSERT_TRUE(converted.has_value());
  EXPECT_EQ(spans(*converted).rfind("亜由美|ちゃんが|", 0), 0)
      << spans(*converted);
  // Those 7 characters are not the model's.
  ASSERT_GE(converted->model_unwritten.size(), 7);
  for (size_t i = 0; i < 7; ++i) EXPECT_TRUE(converted->model_unwritten[i]);
  std::optional<prediction::Result> shown;
  for (int i = 0; i < 600 && !shown.has_value(); ++i) {
    shown = zenz->LiveDisplay(conversion, AyumiBase("あゆみ"), /*start=*/true);
    if (!shown.has_value()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }
  ASSERT_TRUE(shown.has_value());
  EXPECT_EQ(spans(*shown).rfind("亜由美|ちゃんが|", 0), 0) << spans(*shown);
}

// With a real model: a voice result is shown exactly as the recognizer
// delivered it, whatever it holds: Latin letters, digits, symbols, the
// width as given, the punctuation next to numbers (nothing rewrites it:
// not the romaji table, not the model, not the confidence gate).
void VoiceTextIsShownAsRecognized(const std::string& path) {
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  zenz->SetUpdateCallback([] {});
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  struct Case {
    const char* reading;  // as the reverse conversion gives it
    const char* text;     // as the recognizer delivered it
  };
  for (const Case& c : {Case{"AGI", "AGI"},
                        Case{"AGIがじつげんする", "AGIが実現する"},
                        Case{"ChatGPTをつかう", "ChatGPTを使う"},
                        Case{"iPhone15", "iPhone15"},
                        Case{"USBめもり", "USBメモリ"},
                        Case{"3.14", "3.14"},
                        Case{"3、5", "3、5"},
                        Case{"ＡＧＩ", "ＡＧＩ"},
                        Case{"https://example.com/a", "https://example.com/a"}}) {
    SCOPED_TRACE(c.text);
    // The romaji table the user types with (letters, punctuation, AZIK-like
    // keys): it must not touch what was spoken.
    auto table = std::make_shared<composer::Table>();
    for (const auto& [key, value] :
         {std::pair{"a", "あ"}, {"i", "い"}, {"ka", "か"}, {"ga", "が"},
          {"gi", "ぎ"}, {"q", "ん"}, {".", "。"}, {",", "、"}, {"-", "ー"},
          {"/", "・"}}) {
      table->AddRule(key, value, "");
    }
    auto composer_request = std::make_shared<commands::Request>(request);
    auto composer_config = std::make_shared<config::Config>();
    composer::Composer composer(table, composer_request, composer_config);
    composer.InsertSpokenText(c.reading, c.text);
    const ConversionRequest conversion =
        ConversionRequestBuilder()
            .SetComposerData(composer.CreateComposerData())
            .SetConfig(config::Config())
            .SetRequest(request)
            .Build();
    // Mozc's own answer differs from the text, so that a fall back to it
    // would show.
    prediction::Result base;
    base.key = composer.GetQueryForPrediction();  // as the engine has it
    base.value = std::string("mozc:") + c.reading;
    const std::optional<prediction::Result> converted =
        zenz->LiveConvert(conversion, base);
    ASSERT_TRUE(converted.has_value());
    EXPECT_EQ(converted->value, c.text);
    std::optional<prediction::Result> shown;
    for (int i = 0; i < 600 && !shown.has_value(); ++i) {
      shown = zenz->LiveDisplay(conversion, base, /*start=*/true);
      if (!shown.has_value()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
    }
    ASSERT_TRUE(shown.has_value());
    EXPECT_EQ(shown->value, c.text);
  }
  // A user dictionary word still applies next to Latin letters: the blocks
  // are AGI (as recognized), を, and the word put on どうにゅう.
  {
    SCOPED_TRACE("a user word next to Latin letters");
    auto table = std::make_shared<composer::Table>();
    table->AddRule("gi", "ぎ", "");
    auto composer_request = std::make_shared<commands::Request>(request);
    auto composer_config = std::make_shared<config::Config>();
    composer::Composer composer(table, composer_request, composer_config);
    composer.InsertSpokenText(
        "AGIをどうにゅう", "AGIを導入",
        {{"AGI", "AGI", "AGI", live::VoiceSegment::Kind::kOpaque},
         {"を", "を", "を"},
         {"どうにゅう", "導入する", "導入", live::VoiceSegment::Kind::kWord}});
    const ConversionRequest conversion =
        ConversionRequestBuilder()
            .SetComposerData(composer.CreateComposerData())
            .SetConfig(config::Config())
            .SetRequest(request)
            .Build();
    prediction::Result base;
    base.key = composer.GetQueryForPrediction();
    base.value = "mozc:AGIをどうにゅう";
    const std::optional<prediction::Result> converted =
        zenz->LiveConvert(conversion, base);
    ASSERT_TRUE(converted.has_value());
    EXPECT_EQ(converted->value, "AGIを導入する");
  }
}

// With a real model: the live display never decodes in the foreground. A
// reading typed before a fixed part (spoken, or a block the user chose)
// is decoded in the background, the display given once it is done (it
// was decoded at once, the key waiting for the model).
TEST(ZenzSupplementalModelTest, TheLiveDisplayDecodesBeforeAFixedPartInTheBackground) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  zenz->SetUpdateCallback([] {});
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  auto table = std::make_shared<composer::Table>();
  auto composer_request = std::make_shared<commands::Request>(request);
  auto composer_config = std::make_shared<config::Config>();
  composer::Composer composer(table, composer_request, composer_config);
  composer.InsertCharacterPreedit("きょうは");
  composer.InsertSpokenText("AGIをつかう", "AGIを使う");
  const ConversionRequest conversion =
      ConversionRequestBuilder()
          .SetComposerData(composer.CreateComposerData())
          .SetConfig(config::Config())
          .SetRequest(request)
          .Build();
  prediction::Result base;
  base.key = composer.GetQueryForPrediction();
  base.value = "mozc:" + base.key;
  EXPECT_FALSE(zenz->LiveDisplay(conversion, base, /*start=*/true).has_value());
  std::optional<prediction::Result> shown;
  for (int i = 0; i < 600 && !shown.has_value(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    shown = zenz->LiveDisplay(conversion, base, /*start=*/true);
  }
  ASSERT_TRUE(shown.has_value());
  EXPECT_TRUE(absl::EndsWith(shown->value, "AGIを使う")) << shown->value;
  EXPECT_FALSE(absl::StartsWith(shown->value, "mozc:")) << shown->value;
}

TEST(ZenzSupplementalModelTest, VoiceTextIsShownAsRecognized) {
  const std::vector<std::string> models = TestModels();
  if (models.empty()) GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL(S)";
  for (const std::string& model : models) {
    SCOPED_TRACE(model);
    VoiceTextIsShownAsRecognized(model);
  }
}

// With a real model ($MOZC_ZENZ_TEST_MODEL, e.g. zenz-xsmall.gguf): first
// nothing, then zenz's answers once it is loaded.
TEST(ZenzSupplementalModelTest, AnswersOnceLoaded) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  const auto start = std::chrono::steady_clock::now();
  auto zenz = ZenzSupplementalModel::CreateFromFileLoading(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  EXPECT_LT(std::chrono::steady_clock::now() - start,
            std::chrono::milliseconds(100));
  EXPECT_FALSE(zenz->IsAvailable());
  zenz->SetUpdateCallback([] {});
  for (int i = 0; i < 600 && !zenz->IsAvailable(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  ASSERT_TRUE(zenz->IsAvailable());
  absl::Notification done;
  zenz->RequestCompletion(
      "今日は", "いい", "いい",
      [&done](ZenzSupplementalModel::Completion) { done.Notify(); },
      /*threshold=*/0.0);
  EXPECT_TRUE(done.WaitForNotificationWithTimeout(absl::Seconds(60)));
}

// Put out of use (StopBackground) with background work queued and running:
// the warm-up is cancelled, the completion waiting is dropped (answered with
// none) and none is taken any more, so the model is destroyed at once.
// With a real model ($MOZC_ZENZ_TEST_MODEL).
TEST(ZenzSupplementalModelTest, StopBackgroundDropsQueuedWork) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  int calls = 0;
  bool answered = false;
  // Starts the worker (its warm-up first); the completion waits behind it.
  zenz->RequestCompletion(
      "今日は", "いい", "いい",
      [&](ZenzSupplementalModel::Completion completion) {
        ++calls;
        answered = !completion.value.empty();
      },
      /*threshold=*/0.0);
  zenz->StopBackground();
  EXPECT_EQ(calls, 1);
  EXPECT_FALSE(answered);
  EXPECT_FALSE(zenz->IsBackgroundBusy());
  // Asked again: nothing is queued (and no answer comes).
  zenz->RequestCompletion("今日は", "いい", "いい",
                          [&](ZenzSupplementalModel::Completion) { ++calls; },
                          /*threshold=*/0.0);
  EXPECT_FALSE(zenz->IsBackgroundBusy());
  zenz->SetUpdateCallback([] {});  // no more callbacks
  const auto start = std::chrono::steady_clock::now();
  zenz.reset();  // joins the worker, whose warm-up was cancelled
  EXPECT_LT(std::chrono::steady_clock::now() - start,
            std::chrono::milliseconds(200));
  EXPECT_EQ(calls, 1);
}

}  // namespace
}  // namespace mozc::zenz
