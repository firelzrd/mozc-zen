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

// Mozc Zen: a correction made once sticks (zenz_learning.md §2, §6), with a
// real model (: run it with the XSmall and with the
// Small model; the sentences are the ones users reported):
//  - XSmall shows かな漢字変換 as かなかんじ変換 (the confidence gate leaves
//    a span the beam does not agree on in kana): the correction was not
//    recorded at all (the model did not write it), and where it was, the
//    gate put all of the sentence in kana again;
//  - 自動かな漢字変換 is shown 自動化な漢字変換 (both models), one span of
//    kanji whose cut the committed candidate's segments cross: no
//    correction was recorded.
// The display is the model's greedy (LiveDisplay) with the learning that
// RecordCommit makes from the commit as the engine records it: the spans
// shown with who wrote each character, and the spans of the candidate
// chosen from the list of the whole.

#include <chrono>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "base/file/temp_dir.h"
#include "base/system_util.h"
#include "base/util.h"
#include "config/config_handler.h"
#include "converter/inner_segment.h"
#include "data_manager/oss/oss_data_manager.h"
#include "engine/commit_record.h"
#include "engine/commit_record_forms.h"
#include "engine/modules.h"
#include "live/live_editor.h"
#include "prediction/result.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "testing/gunit.h"
#include "zen/file_change_check.h"
#include "zen/learning/classifier.h"
#include "zen/learning/zen_learning.h"
#include "zenz/learned_bias.h"
#include "zenz/zenz_supplemental_model.h"

namespace mozc::zen {
namespace {

using ::mozc::engine::CommitRecord;

struct Case {
  std::string reading;    // what is typed (the composition's reading)
  // Mozc's conversion of it, as the engine hands it to the model (reading,
  // surface of each segment); empty: one segment, the reading.
  std::vector<std::pair<std::string, std::string>> mozc;
  std::string corrected;  // what the user commits
  // The spans of the candidate chosen from the list of the whole (Mozc's
  // segments of it): reading, surface.
  std::vector<std::pair<std::string, std::string>> committed;
};

prediction::Result BaseOf(const Case& c) {
  prediction::Result base;
  base.key = c.reading;
  base.value = c.reading;
  if (!c.mozc.empty()) {
    base.value.clear();
    converter::InnerSegmentBoundaryBuilder builder;
    for (const auto& [key, value] : c.mozc) {
      builder.Add(key.size(), value.size(), key.size(), value.size());
      base.value += value;
    }
    base.inner_segment_boundary = builder.Build(base.key, base.value);
  }
  return base;
}

// The live display of `key` (the model's greedy with the gate).
std::optional<prediction::Result> Display(zenz::ZenzSupplementalModel& zenz,
                                          const Case& c) {
  const std::string& key = c.reading;
  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  const ConversionRequest suggestion =
      ConversionRequestBuilder()
          // The settings of a new user (the conversion forms of the live
          // display: Latin letters in their last form, half-width).
          .SetConfig(config::ConfigHandler::DefaultConfig())
          .SetRequest(request)
          .SetRequestType(ConversionRequest::SUGGESTION)
          .SetKey(key)
          .Build();
  for (int i = 0; i < 100; ++i) {
    // Started once, then asked for.
    std::optional<prediction::Result> r =
        zenz.LiveDisplay(suggestion, BaseOf(c), /*start=*/i == 0);
    if (r.has_value()) return r;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return std::nullopt;
}

// What the engine records of what was shown (CandidateSpans): the spans of
// the result with who wrote each character (the model, but where it did not
// write: unwritten).
std::vector<CommitRecord::Shown> ShownOf(const prediction::Result& r) {
  const size_t length = Util::CharsLen(r.value);
  std::vector<live::Writer> writer(length, live::Writer::kModel);
  if (r.model_unwritten.size() == length) {
    for (size_t i = 0; i < length; ++i) {
      if (r.model_unwritten[i]) writer[i] = live::Writer::kOther;
    }
  }
  std::vector<CommitRecord::Shown> spans;
  size_t pos = 0;
  for (const auto& segment : r.inner_segments()) {
    const size_t n = Util::CharsLen(segment.GetValue());
    spans.push_back({std::string(segment.GetKey()),
                     std::string(segment.GetValue()),
                     std::vector<live::Writer>(writer.begin() + pos,
                                               writer.begin() + pos + n)});
    pos += n;
  }
  return spans;
}

class LearnedKanaKanjiTest : public testing::Test {
 protected:
  void SetUp() override {
    const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
    if (path == nullptr || *path == '\0') {
      GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
    }
    // The modules may write files in the profile: a temporary one.
    absl::StatusOr<TempDirectory> profile =
        TempDirectory::Default().CreateTempDirectory();
    ASSERT_TRUE(profile.ok());
    profile_ = std::make_unique<TempDirectory>(std::move(*profile));
    SystemUtil::SetUserProfileDirectory(profile_->path());
    auto modules = engine::Modules::Create(
        std::make_unique<oss::OssDataManager>());
    ASSERT_TRUE(modules.ok());
    modules_ = std::move(*modules);
    zenz::ZenzModel::Options model_options;
    model_options.n_threads = 4;
    zenz_ = zenz::ZenzSupplementalModel::CreateFromFile(
        path, model_options, zenz::ZenzSupplementalModel::Options());
    ASSERT_NE(zenz_, nullptr);
    zenz_->SetUpdateCallback([] {});
    ZenLearning::Options options;  // in memory
    options.dictionary_stamp = [] { return FileChangeCheck::Stamp(1); };
    // How strongly a correction is pushed is sized by how much more
    // probable the model found its own output (the engine measures it with
    // the model in use, on a thread of its own).
    options.measure_gap =
        [this](const ZenLearning::GapQuery& query)
            -> std::optional<ZenLearning::GapResult> {
      const std::optional<zenz::ZenzSupplementalModel::GapMeasure> measure =
          zenz_->MeasureGap(query.left_context, query.reading, query.original,
                            query.corrected);
      if (!measure.has_value()) return std::nullopt;
      return ZenLearning::GapResult{measure->gap, measure->model};
    };
    learning_ = std::make_unique<ZenLearning>(
        modules_->GetDictionary(), modules_->GetUserDictionary(),
        modules_->GetPosMatcher(),
        KanjiVariants(modules_->GetSingleKanjiDictionary()),
        std::move(options),
        [this](std::shared_ptr<const zenz::LearnedBias> bias) {
          zenz_->SetLearnedBias(std::move(bias));
          zenz_->ClearCache();  // what was decoded before is outdated
        });
  }

  // The display of the case, corrected once if it is not the corrected one
  // already; the display afterwards.
  void CorrectedOnce(const Case& c) {
    const std::optional<prediction::Result> before = Display(*zenz_, c);
    ASSERT_TRUE(before.has_value());
    if (before->value == c.corrected) {
      GTEST_SKIP() << "this model writes " << c.corrected << " itself";
    }
    CommitRecord record;
    record.source = CommitRecord::Source::kSpace;
    record.shown = ShownOf(*before);
    for (const auto& [reading, surface] : c.committed) {
      record.committed.push_back({reading, surface, /*chosen=*/true});
    }
    // Zen sees no width (form_layer.md §13): the engine hands the record
    // over canonical.
    engine::CanonicalizeForLearning(&record);
    const ConversionRequest request;
    ASSERT_EQ(learning_->RecordCommit(request, record), 1)
        << "the correction of " << before->value << " is recorded";
    // The gap measured (on the learning's thread) and the bias made again.
    for (int i = 0; i < 200; ++i) {
      const auto snapshot = learning_->store().GetSnapshot();
      if (!snapshot.entries.empty() &&
          snapshot.entries[0].contexts[0].gap_model != 0) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const std::optional<prediction::Result> after = Display(*zenz_, c);
    ASSERT_TRUE(after.has_value());
    EXPECT_EQ(after->value, c.corrected)
        << "shown " << before->value << " before, corrected once";
  }

  std::unique_ptr<TempDirectory> profile_;
  std::unique_ptr<engine::Modules> modules_;
  std::unique_ptr<zenz::ZenzSupplementalModel> zenz_;
  std::unique_ptr<ZenLearning> learning_;
};

TEST_F(LearnedKanaKanjiTest, AKanaTheGateLeftIsCorrectedOnce) {
  CorrectedOnce({"らいぶかなかんじへんかん",
                 {{"らいぶ", "ライブ"}, {"かなかんじ", "かなかんじ"}, {"へんかん", "変換"}},
                 "ライブかな漢字変換",
                 {{"らいぶ", "ライブ"}, {"かなかんじへんかん", "かな漢字変換"}}});
}

TEST_F(LearnedKanaKanjiTest, AWordShownAsOneAcrossTheSegmentsIsCorrectedOnce) {
  CorrectedOnce({"AIによるじどうかなかんじへんかん",
                 {},
                 "AIによる自動かな漢字変換",
                 {{"AIに", "AIに"},
                  {"よる", "よる"},
                  {"じどう", "自動"},
                  {"かなかんじ", "かな漢字"},
                  {"へんかん", "変換"}}});
}

}  // namespace
}  // namespace mozc::zen

