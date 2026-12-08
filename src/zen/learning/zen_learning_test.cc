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

#include "zen/learning/zen_learning.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "composer/composer.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/pos_matcher.h"
#include "engine/commit_record.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "testing/gunit.h"
#include "zen/engine_settings.h"
#include "zen/file_change_check.h"
#include "zen/form/form_layer.h"
#include "zen/form/last_forms_store.h"
#include "zen/learning/classifier.h"
#include "zen/learning/fake_user_dictionary.h"
#include "zen/learning/learned_store.h"
#include "zen/zenz_switcher.h"
#include "zenz/learned_bias.h"

namespace mozc::zen {
namespace {

using ::mozc::dictionary::Token;
using ::mozc::zenz::LearnedBias;
using ::mozc::zenz::LearnedEntry;
using ::mozc::zenz::LearnedKind;

// (reading, original, surface, kind, triggered)
using E = std::tuple<std::string, std::string, std::string, LearnedKind, bool>;

std::vector<E> Entries(const LearnedBias& bias) {
  std::vector<E> entries;
  for (const LearnedEntry& e : bias.entries()) {
    entries.emplace_back(e.reading, e.original, e.surface, e.kind,
                         e.triggered);
  }
  return entries;
}

class ZenLearningTest : public ::testing::Test {
 protected:
  ZenLearningTest() : pos_matcher_(data_manager_.GetPosMatcherData()) {}

  // The corrections reported to Options::on_correction: (reading, original).
  std::vector<std::pair<std::string, std::string>> corrected_;

  std::unique_ptr<ZenLearning> Make() {
    ZenLearning::Options options;
    // A test double of the dictionary's reading: 高校高校 does not read as
    // こうこう unless a test says it does.
    options.reads_as = [this](absl::string_view value, absl::string_view) {
      return value != "高校高校" || overgrown_ok_.load();
    };
    options.on_correction = [this](absl::string_view reading,
                                   absl::string_view original) {
      corrected_.emplace_back(std::string(reading), std::string(original));
    };
    if (baseline_) {
      options.baseline = [this](const ConversionRequest&,
                                absl::string_view left,
                                absl::string_view reading) {
        return baseline_(std::string(left), std::string(reading));
      };
    }
    if (measure_) {
      options.measure_gap = [this](const ZenLearning::GapQuery& query) {
        return measure_(query);
      };
    }
    options.dictionary_stamp = [this]() -> FileChangeCheck::Stamp {
      return stamp_.load();  // never none here
    };
    return std::make_unique<ZenLearning>(
        user_dictionary_, user_dictionary_, pos_matcher_, KanjiVariants(),
        std::move(options),
        [this](std::shared_ptr<const LearnedBias> bias) {
          std::lock_guard<std::mutex> lock(mutex_);
          installed_.push_back(std::move(bias));
          changed_.notify_all();
        });
  }

  // Waits for the `n`th table installed and returns it.
  std::shared_ptr<const LearnedBias> WaitForInstall(size_t n) {
    std::unique_lock<std::mutex> lock(mutex_);
    EXPECT_TRUE(changed_.wait_for(lock, std::chrono::seconds(10), [&] {
      return installed_.size() >= n;
    })) << "no table " << n;
    return installed_.size() >= n ? installed_[n - 1] : nullptr;
  }
  // Waits until the table installed last is `expected`.
  bool WaitForTable(const std::vector<E>& expected) {
    std::unique_lock<std::mutex> lock(mutex_);
    return changed_.wait_for(lock, std::chrono::seconds(10), [&] {
      return !installed_.empty() && installed_.back() != nullptr &&
             Entries(*installed_.back()) == expected;
    });
  }
  size_t Installs() {
    std::lock_guard<std::mutex> lock(mutex_);
    return installed_.size();
  }

  Token Word(const char* key, const char* value, uint16_t id) {
    return Token(key, value, 0, id, id, Token::USER_DICTIONARY);
  }
  static Correction Fix(std::string reading, std::string original,
                        std::string chosen) {
    Correction c;
    c.reading = std::move(reading);
    c.original = std::move(original);
    c.chosen = std::move(chosen);
    return c;
  }
  ConversionRequest Request(const config::Config& config) {
    return ConversionRequestBuilder()
        .SetConfig(config)
        .SetRequest(request_)
        .SetComposer(composer_)
        .Build();
  }

  const testing::MockDataManager data_manager_;
  const dictionary::PosMatcher pos_matcher_;
  FakeUserDictionary user_dictionary_;
  std::atomic<uint64_t> stamp_ = 1;  // the user dictionary's files
  const commands::Request request_;
  const composer::Composer composer_;
  const config::Config config_;

  std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<std::shared_ptr<const LearnedBias>> installed_;
  std::atomic<bool> overgrown_ok_{false};
  // Options::baseline of Make() (none: no baseline).
  std::function<std::optional<std::vector<engine::CommitRecord::Shown>>(
      const std::string&, const std::string&)>
      baseline_;
  // Options::measure_gap of Make() (none: no gap is measured).
  std::function<std::optional<ZenLearning::GapResult>(
      const ZenLearning::GapQuery&)>
      measure_;
};

TEST_F(ZenLearningTest, TheFirstTableHasTheUserDictionarysWords) {
  user_dictionary_.SetWords(
      {Word("はし", "橋", pos_matcher_.GetGeneralNounId()),
       Word("まさひと", "正仁", pos_matcher_.GetFirstNameId())});
  auto learning = Make();
  const auto bias = WaitForInstall(1);
  ASSERT_NE(bias, nullptr);
  EXPECT_EQ(Entries(*bias),
            (std::vector<E>{{"はし", "", "橋", LearnedKind::kDictionary, false},
                            {"まさひと", "", "正仁", LearnedKind::kName,
                             false}}));
}

TEST_F(ZenLearningTest, ARecordedCorrectionMakesANewTable) {
  user_dictionary_.SetWords(
      {Word("まさひと", "正仁", pos_matcher_.GetFirstNameId())});
  auto learning = Make();
  WaitForInstall(1);
  // Classified with the POS from the dictionaries: a name.
  EXPECT_TRUE(learning->Record(Request(config_),
                               Fix("まさひと", "正人", "正仁")));
  // And a homophone.
  EXPECT_TRUE(learning->Record(Request(config_),
                               Fix("きかい", "機会", "機械")));
  // (The two make one table or two: the last has both.)
  EXPECT_TRUE(WaitForTable({
      {"まさひと", "正人", "正仁", LearnedKind::kName, false},
      {"きかい", "機会", "機械", LearnedKind::kHomophone, true},
      {"まさひと", "", "正仁", LearnedKind::kName, false},
  }));
}

// The gap of a correction is measured on a thread of its own and stored with
// it, and the table is built again with it (zenz_learning.md §5).
TEST_F(ZenLearningTest, TheGapOfACorrectionIsMeasuredAndStored) {
  std::mutex queries_mutex;
  std::vector<ZenLearning::GapQuery> queries;
  measure_ = [&](const ZenLearning::GapQuery& query) {
    std::lock_guard<std::mutex> lock(queries_mutex);
    queries.push_back(query);
    return std::optional<ZenLearning::GapResult>(
        ZenLearning::GapResult{5.0, 77});
  };
  auto learning = Make();
  WaitForInstall(1);
  Correction correction = Fix("きのした", "木下", "樹下");
  correction.sentence_reading = "きのしたさんです";
  correction.sentence_original = "木下さんです";
  correction.sentence_corrected = "樹下さんです";
  correction.sentence_left = "a";
  ASSERT_TRUE(learning->Record(Request(config_), correction));
  std::unique_lock<std::mutex> lock(mutex_);
  EXPECT_TRUE(changed_.wait_for(lock, std::chrono::seconds(10), [&] {
    for (const auto& bias : installed_) {
      if (bias == nullptr) continue;
      for (const LearnedEntry& e : bias->entries()) {
        if (e.surface == "樹下" && !e.contexts.empty() &&
            e.contexts[0].gap_model == 77 && e.contexts[0].gap == 5.0) {
          return true;
        }
      }
    }
    return false;
  })) << "no table with the gap";
  lock.unlock();
  std::lock_guard<std::mutex> queries_lock(queries_mutex);
  ASSERT_EQ(queries.size(), 1);
  EXPECT_EQ(queries[0].left_context, "a");
  EXPECT_EQ(queries[0].reading, "きのしたさんです");
  EXPECT_EQ(queries[0].original, "木下さんです");
  EXPECT_EQ(queries[0].corrected, "樹下さんです");
}

// Without the sentence (or a model: nullopt), nothing is measured and the
// entry keeps the least bonus.
TEST_F(ZenLearningTest, NoGapWithoutTheSentenceOrTheModel) {
  std::atomic<int> calls = 0;
  measure_ = [&](const ZenLearning::GapQuery&) {
    ++calls;
    return std::optional<ZenLearning::GapResult>();
  };
  auto learning = Make();
  WaitForInstall(1);
  EXPECT_TRUE(learning->Record(Request(config_), Fix("きかい", "機会", "機械")));
  Correction correction = Fix("きのした", "木下", "樹下");
  correction.sentence_reading = "きのしたさんです";
  correction.sentence_original = "木下さんです";
  correction.sentence_corrected = "樹下さんです";
  EXPECT_TRUE(learning->Record(Request(config_), correction));
  for (int i = 0; i < 200 && calls.load() < 1; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(calls.load(), 1);  // only the one with the sentence
  const auto bias = WaitForInstall(1);
  for (const LearnedEntry& e : bias->entries()) {
    for (const auto& c : e.contexts) EXPECT_EQ(c.gap_model, 0);
  }
}

// A surface written past its reading is not learned (zenz_learning.md §2).
TEST_F(ZenLearningTest, ASurfaceThatDoesNotReadAsItsReadingIsNotLearned) {
  auto learning = Make();
  WaitForInstall(1);
  EXPECT_FALSE(learning->Record(Request(config_),
                                Fix("こうこう", "高校", "高校高校")));
  EXPECT_TRUE(learning->store().GetSnapshot().entries.empty());
  // The same correction where it does read.
  overgrown_ok_ = true;
  EXPECT_TRUE(learning->Record(Request(config_),
                               Fix("こうこう", "高校", "高校高校")));
}

// A form-only correction (the user chose another width of the text zenz
// wrote) is kept as the user saw it, so that its identity is the text and
// its widths; digits and ASCII only are not kept.
TEST_F(ZenLearningTest, AFormOnlyCorrectionIsKeptAsTheUserSawIt) {
  auto learning = Make();
  WaitForInstall(1);
  Correction half_kana;
  half_kana.reading = "こんぴゅーた";
  half_kana.original = "コンピュータ";
  half_kana.chosen = "コンピュータ";
  half_kana.chosen_forms = form::FormRecord::FromRuns({{0, 6}});
  EXPECT_TRUE(learning->Record(Request(config_), half_kana));
  Correction digits;
  digits.reading = "ひゃく";
  digits.original = "100";
  digits.chosen = "100";
  digits.chosen_forms = form::FormRecord::FromRuns({{0, 3}});
  EXPECT_FALSE(learning->Record(Request(config_), digits));
  // The same widths are no correction.
  Correction same = half_kana;
  same.original_forms = same.chosen_forms;
  EXPECT_FALSE(learning->Record(Request(config_), same));
  const LearnedStore::Snapshot snapshot = learning->store().GetSnapshot();
  ASSERT_EQ(snapshot.entries.size(), 1u);
  EXPECT_EQ(snapshot.entries[0].original, "コンピュータ");
  EXPECT_EQ(snapshot.entries[0].surface, "ｺﾝﾋﾟｭｰﾀ");
}

// Tab learning (prediction_history.md §2.9): a prediction chosen and
// committed is compared with the model's first candidate for its whole
// reading (the baseline B, found in the background); where they differ, the
// differing part is a correction; where they are the same, nothing.
TEST_F(ZenLearningTest, APredictionChosenIsLearnedWhereItDiffersFromTheBaseline) {
  baseline_ = [](const std::string&, const std::string& reading) {
    (void)reading;
    engine::CommitRecord::Shown today, machine;
    today.reading = "きょうは";
    today.surface = "今日は";
    today.writer.assign(3, live::Writer::kModel);
    machine.reading = "きかい";
    machine.surface = "機械";
    machine.writer.assign(2, live::Writer::kModel);
    return std::optional<std::vector<engine::CommitRecord::Shown>>(
        std::vector<engine::CommitRecord::Shown>{today, machine});
  };
  auto learning = Make();
  WaitForInstall(1);
  // The same as the baseline: no signal.
  learning->RecordPrediction(Request(config_), "きょうはきかい", "今日は機械");
  learning->WaitForBackground();
  EXPECT_TRUE(learning->store().GetSnapshot().entries.empty());
  // Another surface: the differing part is a correction (きかい 機械 -> 機会).
  learning->RecordPrediction(Request(config_), "きょうはきかい", "今日は機会");
  learning->WaitForBackground();
  const LearnedStore::Snapshot snapshot = learning->store().GetSnapshot();
  ASSERT_EQ(snapshot.entries.size(), 1u);
  EXPECT_EQ(snapshot.entries[0].reading, "きかい");
  EXPECT_EQ(snapshot.entries[0].original, "機械");
  EXPECT_EQ(snapshot.entries[0].surface, "機会");
}

// No baseline (no model, or it could not): the Zen part is skipped.
TEST_F(ZenLearningTest, NoBaselineNoLearningFromAPrediction) {
  baseline_ = [](const std::string&, const std::string&) {
    return std::optional<std::vector<engine::CommitRecord::Shown>>();
  };
  auto learning = Make();
  WaitForInstall(1);
  learning->RecordPrediction(Request(config_), "きかい", "機会");
  learning->WaitForBackground();
  EXPECT_TRUE(learning->store().GetSnapshot().entries.empty());
}

// The last form of a group (LAST_FORM) moves only with the user's explicit
// choice of a width, even where the choice is not kept as a correction
// (digits), and is saved and cleared with the learning.
TEST_F(ZenLearningTest, TheLastFormMovesOnlyWithAnExplicitChoice) {
  form::LastFormsStore::Global().Clear();
  auto learning = Make();
  WaitForInstall(1);
  EXPECT_EQ(form::LastFormsStore::Global().Get().Get(form::FormGroup::kDigit),
            form::Width::kHalf);
  Correction digits;
  digits.reading = "ひゃく";
  digits.original = "100";
  digits.chosen = "100";
  digits.chosen_forms = form::FormRecord::FromRuns({{0, 3}});
  EXPECT_FALSE(learning->Record(Request(config_), digits));  // not kept
  EXPECT_EQ(form::LastFormsStore::Global().Get().Get(form::FormGroup::kDigit),
            form::Width::kFull);
  // The same widths are no choice.
  form::LastFormsStore::Global().Clear();
  Correction same = digits;
  same.original_forms = same.chosen_forms;
  learning->Record(Request(config_), same);
  EXPECT_EQ(form::LastFormsStore::Global().Get().Get(form::FormGroup::kDigit),
            form::Width::kHalf);
  learning->Record(Request(config_), digits);
  learning->Clear();
  EXPECT_EQ(form::LastFormsStore::Global().Get().Get(form::FormGroup::kDigit),
            form::Width::kHalf);
}

// The table is built from canonical text: a form-only correction is not
// pushed (it is for the exit), a correction of the content is pushed as
// canonical text, and the widths of both are kept apart.
TEST_F(ZenLearningTest, TheTableIsCanonicalAndKeepsTheWidthsApart) {
  auto learning = Make();
  WaitForInstall(1);
  Correction half_kana;
  half_kana.reading = "こんぴゅーた";
  half_kana.original = "コンピュータ";
  half_kana.chosen = "コンピュータ";
  half_kana.chosen_forms = form::FormRecord::FromRuns({{0, 6}});
  ASSERT_TRUE(learning->Record(Request(config_), half_kana));
  Correction fix;
  fix.reading = "あぎ";
  fix.original = "アギ";
  fix.chosen = "agi";
  fix.chosen_forms = form::FormRecord::FromRuns({{0, 3}});
  ASSERT_TRUE(learning->Record(Request(config_), fix));
  EXPECT_TRUE(WaitForTable({{"あぎ", "アギ", "agi", LearnedKind::kOrthographic,
                             true}}));
  const std::shared_ptr<const LearnedBias> bias = installed_.back();
  ASSERT_NE(bias, nullptr);
  ASSERT_NE(bias->FormsOf("こんぴゅーた", "コンピュータ"), nullptr);
  EXPECT_EQ(*bias->FormsOf("こんぴゅーた", "コンピュータ"),
            form::FormRecord::FromRuns({{0, 6}}));
  ASSERT_NE(bias->FormsOf("あぎ", "agi"), nullptr);
  EXPECT_EQ(*bias->FormsOf("あぎ", "agi"), form::FormRecord::FromRuns({{0, 3}}));
  EXPECT_EQ(bias->FormsOf("あぎ", "アギ"), nullptr);
}

// A half-width katakana word reads as its reading (the text is canonical:
// the width is not the alignment's business).
TEST_F(ZenLearningTest, AnotherWidthOfTheTextThatChangedIsKeptWithItsWidth) {
  auto learning = Make();
  WaitForInstall(1);
  Correction fix;
  fix.reading = "あぎ";
  fix.original = "アギ";
  fix.chosen = "agi";
  fix.chosen_forms = form::FormRecord::FromRuns({{0, 3}});
  EXPECT_TRUE(learning->Record(Request(config_), fix));
  const LearnedStore::Snapshot snapshot = learning->store().GetSnapshot();
  ASSERT_EQ(snapshot.entries.size(), 1u);
  EXPECT_EQ(snapshot.entries[0].surface, "ａｇｉ");
}

TEST_F(ZenLearningTest, NothingRecordedWhereMozcLearnsNothing) {
  auto learning = Make();
  WaitForInstall(1);
  config::Config incognito;
  incognito.set_incognito_mode(true);
  EXPECT_FALSE(
      learning->Record(Request(incognito), Fix("きかい", "機会", "機械")));
  config::Config read_only;
  read_only.set_history_learning_level(config::Config::READ_ONLY);
  EXPECT_FALSE(
      learning->Record(Request(read_only), Fix("きかい", "機会", "機械")));
  // Not learned by the classifier.
  EXPECT_FALSE(
      learning->Record(Request(config_), Fix("きかい", "機械", "機械")));
  EXPECT_TRUE(learning->store().GetSnapshot().entries.empty());
  EXPECT_EQ(learning->store().generation(), 0);
}

// A commit (zenz_learning.md §2): the corrections it makes.
engine::CommitRecord CorrectedCommit() {
  engine::CommitRecord record;
  const std::vector<live::Writer> model(3, live::Writer::kModel);
  record.shown = {{"きかいを", "機会を", model}, {"とめる", "止める", model}};
  record.committed = {{"きかいを", "機械を"}, {"とめる", "止める"}};
  record.history = {"工場の"};
  record.preceding_text = "この工場の";
  return record;
}

TEST_F(ZenLearningTest, ACommitsCorrectionsAreRecorded) {
  // A word: を after it is not part of the correction.
  user_dictionary_.SetWords(
      {Word("きかい", "機会", pos_matcher_.GetGeneralNounId())});
  auto learning = Make();
  WaitForInstall(1);
  EXPECT_EQ(learning->RecordCommit(Request(config_), CorrectedCommit()), 1);
  const LearnedStore::Snapshot snapshot = learning->store().GetSnapshot();
  ASSERT_EQ(snapshot.entries.size(), 1);
  const LearnedEntry& entry = snapshot.entries[0];
  EXPECT_EQ(std::tie(entry.reading, entry.original, entry.surface),
            std::make_tuple("きかい", "機会", "機械"));
  ASSERT_EQ(entry.contexts.size(), 1);
  EXPECT_EQ(entry.contexts[0].left, "工場の");
  EXPECT_EQ(entry.contexts[0].right, "をとめる");
  // What was shown, committed as it was: nothing.
  engine::CommitRecord unchanged = CorrectedCommit();
  unchanged.committed[0].surface = "機会を";
  EXPECT_EQ(learning->RecordCommit(Request(config_), unchanged), 0);
}

// Every correction detected is reported (what zenz wrote and was changed),
// whether it is stored or not, so that the engine forgets it from Mozc's
// history (prediction_history.md §2.4).
TEST_F(ZenLearningTest, EveryCorrectionDetectedIsReported) {
  auto learning = Make();
  WaitForInstall(1);
  learning->RecordCommit(Request(config_), CorrectedCommit());
  EXPECT_THAT(corrected_, ::testing::ElementsAre(
                              std::make_pair(std::string("きかいを"),
                                             std::string("機会を"))));
  // What was shown, committed as it was: nothing is reported.
  corrected_.clear();
  engine::CommitRecord unchanged = CorrectedCommit();
  unchanged.committed[0].surface = "機会を";
  learning->RecordCommit(Request(config_), unchanged);
  EXPECT_TRUE(corrected_.empty());
  // Nothing is detected where Mozc learns nothing.
  config::Config incognito;
  incognito.set_incognito_mode(true);
  learning->RecordCommit(Request(incognito), CorrectedCommit());
  EXPECT_TRUE(corrected_.empty());
}

TEST_F(ZenLearningTest, NoCommitDetectedWhereMozcLearnsNothing) {
  auto learning = Make();
  WaitForInstall(1);
  config::Config incognito;
  incognito.set_incognito_mode(true);
  EXPECT_EQ(learning->RecordCommit(Request(incognito), CorrectedCommit()), 0);
  config::Config read_only;
  read_only.set_history_learning_level(config::Config::READ_ONLY);
  EXPECT_EQ(learning->RecordCommit(Request(read_only), CorrectedCommit()), 0);
  composer::Composer password;
  password.SetInputFieldType(commands::Context::PASSWORD);
  EXPECT_EQ(learning->RecordCommit(ConversionRequestBuilder()
                                       .SetConfig(config_)
                                       .SetRequest(request_)
                                       .SetComposer(password)
                                       .Build(),
                                   CorrectedCommit()),
            0);
  EXPECT_TRUE(learning->store().GetSnapshot().entries.empty());
  EXPECT_EQ(learning->store().generation(), 0);
}

// The engine's commits reach the learning through ZenzSwitcher (the
// supplemental model's Learn), also while no model is in use.
TEST_F(ZenLearningTest, CommitsThroughTheSwitcher) {
  ZenzSwitcher switcher([](const ZenzEngineSettings&) {
    return std::unique_ptr<ZenzSwitcher::Model>();
  });
  switcher.Learn(Request(config_), CorrectedCommit());  // no learning: none
  switcher.SetLearning(Make());
  WaitForInstall(1);
  switcher.Learn(Request(config_), CorrectedCommit());
  EXPECT_EQ(switcher.learning()->store().GetSnapshot().entries.size(), 1);
}

TEST_F(ZenLearningTest, DeleteAndClear) {
  user_dictionary_.SetWords(
      {Word("はし", "橋", pos_matcher_.GetGeneralNounId())});
  auto learning = Make();
  WaitForInstall(1);
  learning->Record(Request(config_), Fix("きかい", "機会", "機械"));
  learning->Record(Request(config_), Fix("いし", "意思", "意志"));
  learning->DeleteSurface("きかい", "機械");
  EXPECT_TRUE(WaitForTable({
      {"いし", "意思", "意志", LearnedKind::kHomophone, true},
      {"はし", "", "橋", LearnedKind::kDictionary, false},
  }));
  // Cleared: the user dictionary's words stay (they are not learned).
  learning->Clear();
  EXPECT_TRUE(WaitForTable({
      {"はし", "", "橋", LearnedKind::kDictionary, false},
  }));
}

TEST_F(ZenLearningTest, AChangedUserDictionaryMakesANewTable) {
  user_dictionary_.SetWords(
      {Word("はし", "橋", pos_matcher_.GetGeneralNounId())});
  auto learning = Make();
  WaitForInstall(1);
  // The files as they were: a confirming read of the same words (no new
  // table), then nothing to read.
  learning->CheckUserDictionary();
  learning->CheckUserDictionary();
  // Changed: a new table with the new words.
  user_dictionary_.SetWords(
      {Word("はし", "箸", pos_matcher_.GetGeneralNounId())});
  stamp_ = 2;
  learning->CheckUserDictionary();
  const auto bias = WaitForInstall(2);
  ASSERT_NE(bias, nullptr);
  EXPECT_EQ(Entries(*bias),
            (std::vector<E>{
                {"はし", "", "箸", LearnedKind::kDictionary, false}}));
  // A correction afterwards: one more table, no table in between.
  learning->Record(Request(config_), Fix("きかい", "機会", "機械"));
  WaitForInstall(3);
  learning.reset();
  EXPECT_EQ(Installs(), 3);
}

// The tables go to the model in use through ZenzSwitcher (as the engine
// wires them).
TEST_F(ZenLearningTest, IntoTheModelInUse) {
  std::mutex mutex;
  ZenzSwitcher::Model* model = nullptr;
  ZenzSwitcher switcher([&](const ZenzEngineSettings&) {
    auto built = std::make_unique<ZenzSwitcher::Model>(
        nullptr, ZenzSwitcher::Model::Options());
    std::lock_guard<std::mutex> lock(mutex);
    model = built.get();
    return built;
  });
  switcher.Want(ZenzEngineSettings{.model_path = "/models/zenz.gguf"});
  for (int i = 0; i < 1000 && switcher.installs() < 1; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_EQ(switcher.installs(), 1);

  user_dictionary_.SetWords(
      {Word("はし", "橋", pos_matcher_.GetGeneralNounId())});
  ZenLearning::Options options;
  options.dictionary_stamp = [] { return FileChangeCheck::Stamp(1); };
  ZenLearning learning(
      user_dictionary_, user_dictionary_, pos_matcher_, KanjiVariants(),
      std::move(options),
      [&switcher](std::shared_ptr<const LearnedBias> bias) {
        switcher.SetLearnedBias(std::move(bias));
      });
  learning.Record(Request(config_), Fix("きかい", "機会", "機械"));
  const std::vector<E> expected = {
      {"きかい", "機会", "機械", LearnedKind::kHomophone, true},
      {"はし", "", "橋", LearnedKind::kDictionary, false},
  };
  bool got = false;
  for (int i = 0; i < 2000 && !got; ++i) {
    std::shared_ptr<const LearnedBias> bias;
    {
      std::lock_guard<std::mutex> lock(mutex);
      bias = model->learned_bias();
    }
    got = bias != nullptr && Entries(*bias) == expected;
    if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(got);
}

}  // namespace
}  // namespace mozc::zen
