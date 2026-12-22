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

// What a session's commits teach zenz (docs/design_doc/zenz_learning.md
// §2): through Space and through the live editor, with a supplemental model
// that converts by a table in zenz's place and hands the commits to the
// engine's learning.

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <chrono>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "composer/key_parser.h"
#include "config/config_handler.h"
#include "converter/attribute.h"
#include "converter/inner_segment.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/pos_matcher.h"
#include "engine/commit_record.h"
#include "engine/engine.h"
#include "engine/modules.h"
#include "engine/supplemental_model_interface.h"
#include "prediction/result.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "session/session_handler.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "zen/file_change_check.h"
#include "zen/learning/classifier.h"
#include "zen/learning/fake_user_dictionary.h"
#include "zen/learning/learned_store.h"
#include "zen/learning/zen_learning.h"
#include "zenz/learned_bias.h"

namespace mozc::zen {
namespace {

using ::mozc::engine::CommitRecord;

// zenz in a table: each reading's conversion (one span), then its
// alternatives; the commits go to a ZenLearning.
class TableModel : public engine::SupplementalModelInterface {
 public:
  explicit TableModel(dictionary::PosMatcher pos_matcher) {
    // The words corrections are made of (を after them is not part of one).
    user_dictionary_.SetWords(
        {FakeUserDictionary::Word("きかい", "機械",
                                  pos_matcher.GetGeneralNounId())});
    ZenLearning::Options options;
    options.dictionary_stamp = [] { return FileChangeCheck::Stamp(1); };
    learning_ = std::make_unique<ZenLearning>(
        user_dictionary_, user_dictionary_, pos_matcher, KanjiVariants(),
        std::move(options), [](std::shared_ptr<const zenz::LearnedBias>) {});
  }

  bool IsAvailable() const override { return true; }
  void PostCorrect(const ConversionRequest& request,
                   std::vector<prediction::Result>& results) const override {
    if (results.empty()) return;
    const auto it = table_.find(std::string(request.key()));
    if (it == table_.end()) return;
    std::vector<prediction::Result> converted;
    for (const std::string& value : Ordered(request.key(), it->second)) {
      converted.push_back(
          Converted(results.front(), std::string(request.key()), value));
    }
    for (prediction::Result& r : results) {
      if (r.value != it->second.front()) converted.push_back(std::move(r));
    }
    results = std::move(converted);
  }
  std::optional<prediction::Result> LiveDisplay(
      const ConversionRequest& request, const prediction::Result& base,
      bool start) const override {
    return LiveConvert(request, base);
  }
  std::optional<prediction::Result> LiveConvert(
      const ConversionRequest& request,
      const prediction::Result& base) const override {
    const auto it = table_.find(base.key);
    if (it == table_.end()) return std::nullopt;
    return Converted(base, base.key, Ordered(base.key, it->second).front());
  }
  void Learn(const ConversionRequest& request,
             const CommitRecord& record) const override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      records_.push_back(record);
    }
    learning_->RecordCommit(request, record);
  }

  std::vector<CommitRecord> records() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_;
  }
  // The corrections learned: (reading, original, surface, right).
  std::vector<std::tuple<std::string, std::string, std::string, std::string>>
  Learned() const {
    std::vector<std::tuple<std::string, std::string, std::string, std::string>>
        learned;
    for (const zenz::LearnedEntry& e :
         learning_->store().GetSnapshot().entries) {
      learned.emplace_back(e.reading, e.original, e.surface,
                           e.contexts.empty() ? "" : e.contexts[0].right);
    }
    return learned;
  }

  std::map<std::string, std::vector<std::string>> table_ = {
      {"きかいを", {"機会を", "機械を"}},
      {"きかい", {"機械"}},
      // A word written both ways; a correction is word-bound: いまから is
      // 今から whatever was learned for いま.
      {"いま", {"今", "いま"}},
      {"いまから", {"今から"}},
  };
  // Whether the table is read as zenz with the learned bias: a learned
  // correction (reading, original -> surface) puts its surface first.
  bool apply_learned_ = false;

 private:
  std::vector<std::string> Ordered(absl::string_view key,
                                   std::vector<std::string> values) const {
    if (!apply_learned_ || values.empty()) return values;
    for (const zenz::LearnedEntry& e :
         learning_->store().GetSnapshot().entries) {
      if (e.reading != key || e.original != values.front()) continue;
      const auto it = std::find(values.begin(), values.end(), e.surface);
      if (it == values.end()) continue;
      std::rotate(values.begin(), it, it + 1);
      break;
    }
    return values;
  }

  static prediction::Result Converted(const prediction::Result& base,
                                      absl::string_view key,
                                      absl::string_view value) {
    prediction::Result r = base;
    r.key = std::string(key);
    r.value = std::string(value);
    converter::InnerSegmentBoundaryBuilder builder;
    // A result ending in a function word (から) carries its content word
    // (いま, 今) as the converter's results do: the history learns it.
    size_t content_key = key.size();
    size_t content_value = value.size();
    constexpr absl::string_view kKara = "から";
    if (absl::EndsWith(key, kKara) && absl::EndsWith(value, kKara) &&
        key.size() > kKara.size()) {
      content_key -= kKara.size();
      content_value -= kKara.size();
    }
    builder.Add(key.size(), value.size(), content_key, content_value);
    r.inner_segment_boundary = builder.Build(r.key, r.value);
    r.attributes |= converter::Attribute::SUPPLEMENTAL_MODEL;
    r.model_unwritten.clear();
    r.cost = base.cost - 1;
    return r;
  }

  FakeUserDictionary user_dictionary_;
  std::unique_ptr<ZenLearning> learning_;
  mutable std::mutex mutex_;
  mutable std::vector<CommitRecord> records_;
};

class CommitLearningTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    const testing::MockDataManager data_manager;
    auto model = std::make_unique<TableModel>(
        dictionary::PosMatcher(data_manager.GetPosMatcherData()));
    model_ = model.get();
    auto modules = engine::ModulesPresetBuilder()
                       .PresetSupplementalModel(std::move(model))
                       .Build(std::make_unique<testing::MockDataManager>());
    ASSERT_TRUE(modules.ok());
    auto engine = Engine::CreateEngine(*std::move(modules));
    ASSERT_TRUE(engine.ok());
    handler_ = std::make_unique<SessionHandler>(*std::move(engine));
    commands::Command create;
    create.mutable_input()->set_type(commands::Input::CREATE_SESSION);
    ASSERT_TRUE(handler_->EvalCommand(&create));
    id_ = create.output().id();

    commands::Command request;
    request.mutable_input()->set_id(id_);
    request.mutable_input()->set_type(commands::Input::SET_REQUEST);
    commands::Request* r = request.mutable_input()->mutable_request();
    r->set_enable_live_conversion(true);
    // A session using zenz (as zen_engine.cc's ApplyZenRequest).
    r->mutable_decoder_experiment_params()
        ->set_disable_legacy_rewriter_in_all_conversion_mode(
            RewriterInterface::kDisableCollocation);
    ASSERT_TRUE(handler_->EvalCommand(&request));
    Key("ON");
  }

  // The config is global: a test's incognito mode must not stay for the
  // next ones.
  void TearDown() override { SetConfig(config::Config()); }

  void SetConfig(const config::Config& config) {
    commands::Command command;
    command.mutable_input()->set_id(id_);
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *command.mutable_input()->mutable_config() = config;
    ASSERT_TRUE(handler_->EvalCommand(&command));
  }

  commands::Output Key(absl::string_view name) {
    commands::Command command;
    command.mutable_input()->set_id(id_);
    command.mutable_input()->set_type(commands::Input::SEND_KEY);
    EXPECT_TRUE(
        KeyParser::ParseKey(name, command.mutable_input()->mutable_key()));
    *command.mutable_input()->mutable_context() = context_;
    EXPECT_TRUE(handler_->EvalCommand(&command));
    if (command.output().has_result()) {
      committed_ += command.output().result().value();
      context_.set_preceding_text(context_.preceding_text() +
                                  command.output().result().value());
    }
    return command.output();
  }
  commands::Output Type(absl::string_view keys) {
    commands::Output output;
    for (const char c : keys) output = Key(std::string(1, c));
    return output;
  }
  static std::string Preedit(const commands::Output& output) {
    std::string text;
    for (const auto& segment : output.preedit().segment()) {
      text += segment.value();
    }
    return text;
  }

  TableModel* model_ = nullptr;
  std::unique_ptr<SessionHandler> handler_;
  uint64_t id_ = 0;
  commands::Context context_;
  std::string committed_;
};

using Learned =
    std::vector<std::tuple<std::string, std::string, std::string, std::string>>;

TEST_F(CommitLearningTest, SpaceToAnotherSentence) {
  ASSERT_EQ(Preedit(Type("kikaiwo")), "機会を");
  // Space: from what was shown to the next.
  ASSERT_EQ(Preedit(Key("Space")), "機械を");
  Key("Enter");
  EXPECT_EQ(committed_, "機械を");
  ASSERT_EQ(model_->records().size(), 1);
  EXPECT_EQ(model_->records()[0].source, CommitRecord::Source::kSpace);
  EXPECT_EQ(model_->Learned(), Learned({{"きかい", "機会", "機械", "を"}}));
}

TEST_F(CommitLearningTest, EnterOnWhatWasShownTeachesNothing) {
  ASSERT_EQ(Preedit(Type("kikaiwo")), "機会を");
  Key("Space");
  ASSERT_EQ(Preedit(Key("Up")), "機会を");  // back to what was shown
  Key("Enter");
  EXPECT_EQ(committed_, "機会を");
  ASSERT_EQ(model_->records().size(), 1);
  EXPECT_TRUE(model_->Learned().empty());
  // Nor Enter on the live conversion itself.
  ASSERT_EQ(Preedit(Type("kikaiwo")), "機会を");
  Key("Enter");
  EXPECT_EQ(committed_, "機会を機会を");
  EXPECT_TRUE(model_->Learned().empty());
}

TEST_F(CommitLearningTest, TheLiveEditorsBlock) {
  // Enter commits up to the block (zen_config.enter_commits_to_block).
  config::Config config = config::ConfigHandler::DefaultConfig();
  config.mutable_zen_config()->set_enter_commits_to_block(true);
  SetConfig(config);
  ASSERT_EQ(Preedit(Type("kikaiwo")), "機会を");
  // Resized to before を: the block is converted by itself (shown in its
  // reading, and the block after it, until the keys pause).
  ASSERT_EQ(Preedit(Key("Shift Left")), "きかいを");
  // Enter while the kana is shown commits the conversion: the kana only shows
  // the boundary, and what is committed must not depend on a 400 ms timing.
  Key("Enter");
  EXPECT_EQ(committed_, "機械");
  ASSERT_EQ(model_->records().size(), 1);
  const CommitRecord first = model_->records()[0];
  EXPECT_EQ(first.source, CommitRecord::Source::kLiveEditor);
  EXPECT_EQ(first.following, "を");
  EXPECT_EQ(model_->Learned(), Learned({{"きかい", "機会", "機械", "を"}}));

  // The rest, as shown: nothing more to learn, and Mozc has learned the
  // block (it is the history the next commit comes after).
  Key("Enter");
  EXPECT_EQ(committed_, "機械を");
  ASSERT_EQ(model_->records().size(), 2);
  EXPECT_EQ(model_->records()[1].history, std::vector<std::string>({"機械"}));
  EXPECT_EQ(model_->Learned().size(), 1);
}

// A prediction accepted (Tab, then the blocks entered with the block-move key
// and Enter) is not a correction: the part taken in as typed counts as what
// zenz wrote (live_editor.md §9).
TEST_F(CommitLearningTest, AcceptingAPredictionTeachesNothing) {
  ASSERT_EQ(Preedit(Type("kikaiwo")), "機会を");
  const std::string predicted = Preedit(Key("Tab"));
  ASSERT_FALSE(predicted.empty());
  Key("Left");  // takes the prediction in, enters its blocks
  Key("Enter");
  EXPECT_FALSE(committed_.empty());
  EXPECT_TRUE(model_->Learned().empty()) << committed_;
}

TEST_F(CommitLearningTest, NothingInIncognitoMode) {
  config::Config config;
  config.set_incognito_mode(true);
  SetConfig(config);
  Type("kikaiwo");
  Key("Space");
  Key("Enter");
  Type("kikaiwo");
  Key("Shift Left");
  Key("Enter");
  EXPECT_EQ(committed_, "機械を機械を");
  EXPECT_TRUE(model_->Learned().empty());
}

TEST_F(CommitLearningTest, NothingInAPasswordField) {
  commands::Command command;
  command.mutable_input()->set_id(id_);
  command.mutable_input()->set_type(commands::Input::SEND_COMMAND);
  command.mutable_input()->mutable_command()->set_type(
      commands::SessionCommand::SWITCH_INPUT_FIELD_TYPE);
  command.mutable_input()->mutable_context()->set_input_field_type(
      commands::Context::PASSWORD);
  ASSERT_TRUE(handler_->EvalCommand(&command));
  Type("kikaiwo");
  Key("Space");
  Key("Enter");
  // (Nothing is converted there.)
  EXPECT_EQ(committed_, "きかいを");
  EXPECT_TRUE(model_->Learned().empty());
}

// The principle of zenz_learning.md §0: what the user did not correct is
// never learned. A correction (今 -> いま) is word-bound, so いまから is
// still 今から; committing that as shown corrects nothing, and must not
// bring 今 back for いま. Mozc's UserHistoryPredictor learns the content
// word of every committed segment (InsertHistoryForConversionSegments: いま
// -> 今 from 今から) and its results come before zenz's (and so before the
// learned correction); it does not learn the content word of what zenz
// showed and the user committed unchanged (ConversionRequest::
// IsModelOutputAsShown(), made by EngineConverter).
TEST_F(CommitLearningTest, AnUncorrectedCommitDoesNotUndoACorrection) {
  model_->apply_learned_ = true;
  // いま is two characters: shown converted, not as a short input in kana.
  config::Config config = config::ConfigHandler::DefaultConfig();
  config.mutable_zen_config()->set_short_kana_chars(0);
  SetConfig(config);
  // いま is shown as 今; the user corrects it to いま.
  ASSERT_EQ(Preedit(Type("ima")), "今");
  ASSERT_EQ(Preedit(Key("Space")), "いま");
  Key("Enter");
  ASSERT_EQ(committed_, "いま");
  ASSERT_EQ(model_->Learned(), Learned({{"いま", "今", "いま", ""}}));
  // Learned: いま now comes as いま.
  ASSERT_EQ(Preedit(Type("ima")), "いま");
  Key("Escape");
  Key("Escape");

  // いまから is 今から (the correction is word-bound); committed as shown.
  ASSERT_EQ(Preedit(Type("imakara")), "今から");
  Key("Enter");
  ASSERT_EQ(committed_, "いま今から");
  // Nothing was corrected, so zenz learned nothing more.
  EXPECT_EQ(model_->Learned(), Learned({{"いま", "今", "いま", ""}}));

  // And いま is still いま.
  EXPECT_EQ(Preedit(Type("ima")), "いま");
}

}  // namespace
}  // namespace mozc::zen
