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

// The rules of the candidate lists (docs/design_doc/candidate_lists.md §8),
// checked after every key of random key sequences sent to a session: the
// real engine on the test dictionary, with a model that converts by a table
// in zenz's place and writes what zenz may write (a symbol followed by
// U+FE0E, a word twice, the reading in kana among its alternatives).

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/string_view.h"
#include "base/strings/japanese.h"
#include "base/util.h"
#include "composer/key_parser.h"
#include "config/config_handler.h"
#include "converter/attribute.h"
#include "converter/inner_segment.h"
#include "data_manager/testing/mock_data_manager.h"
#include "engine/engine.h"
#include "engine/modules.h"
#include "engine/supplemental_model_interface.h"
#include "prediction/result.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "session/session_handler.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc::zen {
namespace {

// zenz in a table: each reading's conversions, the first shown.
class TableModel : public engine::SupplementalModelInterface {
 public:
  bool IsAvailable() const override { return true; }
  void PostCorrect(const ConversionRequest& request,
                   std::vector<prediction::Result>& results) const override {
    if (results.empty()) return;
    const auto it = kTable.find(std::string(request.key()));
    if (it == kTable.end()) return;
    std::vector<prediction::Result> converted;
    for (const std::string& value : it->second) {
      converted.push_back(
          Converted(results.front(), std::string(request.key()), value));
    }
    for (prediction::Result& r : results) converted.push_back(std::move(r));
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
    const auto it = kTable.find(base.key);
    if (it == kTable.end()) return std::nullopt;
    return Converted(base, base.key, it->second.front());
  }

 private:
  static prediction::Result Converted(const prediction::Result& base,
                                      absl::string_view key,
                                      absl::string_view value) {
    prediction::Result r = base;
    r.key = std::string(key);
    r.value = std::string(value);
    converter::InnerSegmentBoundaryBuilder builder;
    builder.Add(key.size(), value.size(), key.size(), value.size());
    r.inner_segment_boundary = builder.Build(r.key, r.value);
    r.attributes |= converter::Attribute::SUPPLEMENTAL_MODEL;
    r.model_unwritten.clear();
    r.cost = base.cost - 1;
    return r;
  }

  // What zenz may write: a symbol with U+FE0E (Mozc's symbol has none), a
  // word twice, the reading in kana after its conversion, a word the
  // dictionary lacks.
  inline static const std::map<std::string, std::vector<std::string>> kTable =
      {
          {"うえや", {"↑\xEF\xB8\x8E", "上や", "↑\xEF\xB8\x8E"}},
          {"うえ", {"上", "うえ", "ウエ"}},
          {"いま", {"今", "いま", "今"}},
          {"いまから", {"今から", "いまから"}},
          {"きかい", {"機械", "機会"}},
          {"きかいを", {"機会を", "機械を", "きかいを"}},
          {"わたし", {"私", "わたし"}},
          {"こうえん", {"公園", "講演", "公園"}},
          {"を", {"を"}},
      };
};

// How a writing looks (candidate_lists.md §8, L3), written here again: the
// test does not take the product's definition (live::SameWriting) on trust.
std::string AsItLooks(absl::string_view value) {
  return absl::StrReplaceAll(value, {{"\xEF\xB8\x8E", ""}});
}

bool IsKanaOnly(absl::string_view value) {
  const Util::ScriptType type = Util::GetScriptType(value);
  return type == Util::HIRAGANA || type == Util::KATAKANA;
}

// Whether romaji is still being typed (shown in full width: "上ｙ").
bool HasAscii(absl::string_view text) {
  const std::string half = japanese::FullWidthAsciiToHalfWidthAscii(text);
  return std::any_of(half.begin(), half.end(),
                     [](const char c) { return c > 0 && c < 0x80; });
}

std::string Preedit(const commands::Output& output) {
  std::string text;
  for (const auto& segment : output.preedit().segment()) {
    text += segment.value();
  }
  return text;
}

std::vector<std::string> Values(const commands::Output& output) {
  std::vector<std::string> values;
  for (const auto& c : output.candidate_window().candidate()) {
    values.push_back(c.value());
  }
  return values;
}

bool IsTypingList(const commands::Output& output) {
  return output.has_candidate_window() &&
         output.candidate_window().category() == commands::SUGGESTION;
}

bool IsPredictionList(const commands::Output& output) {
  return output.has_candidate_window() &&
         output.candidate_window().category() == commands::PREDICTION;
}

class CandidateListRulesTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    auto modules = engine::ModulesPresetBuilder()
                       .PresetSupplementalModel(std::make_unique<TableModel>())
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
    Send("ON");
  }

  void TearDown() override { SetShortKana(2); }

  void SetShortKana(const int32_t chars) {
    config::Config config = config::ConfigHandler::GetCopiedConfig();
    config.mutable_zen_config()->set_short_kana_chars(chars);
    commands::Command command;
    command.mutable_input()->set_id(id_);
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *command.mutable_input()->mutable_config() = config;
    ASSERT_TRUE(handler_->EvalCommand(&command));
  }

  commands::Output Send(absl::string_view name) {
    commands::Command command;
    command.mutable_input()->set_id(id_);
    command.mutable_input()->set_type(commands::Input::SEND_KEY);
    EXPECT_TRUE(
        KeyParser::ParseKey(name, command.mutable_input()->mutable_key()));
    EXPECT_TRUE(handler_->EvalCommand(&command));
    return command.output();
  }

  // Sends a key and checks the rules on the output after the one before.
  void Key(absl::string_view name) {
    const commands::Output before = last_;
    const commands::Output after = Send(name);
    history_.push_back(std::string(name));
    const bool letter = name.size() == 1 && name[0] >= 'a' && name[0] <= 'z';
    // Tab's list and the keys in it keep the reading; a letter after them
    // starts another input.
    const bool in_tab_list = name == "Tab" || ((name == "Down" ||
                                                name == "Up" ||
                                                name == "PageDown") &&
                                               tab_list_);
    if (letter && reading_known_ && !tab_list_) {
      romaji_ += name;
    } else if (!in_tab_list) {
      reading_known_ = false;
    }
    tab_list_ = in_tab_list && IsPredictionList(after);
    Check(name, before, after);
    last_ = after;
    if (!after.has_preedit()) {
      reading_known_ = true;
      romaji_.clear();
    }
  }

  // The first time a rule is broken: the rule, what broke it, the keys.
  void Broken(absl::string_view rule, absl::string_view what) {
    if (!broken_.emplace(std::string(rule), 0).second) return;
    const size_t from = history_.size() > 20 ? history_.size() - 20 : 0;
    ADD_FAILURE() << rule << ": " << what << "\n  keys: "
                  << absl::StrJoin(history_.begin() + from, history_.end(),
                                   " ");
  }

  void Check(absl::string_view key, const commands::Output& before,
             const commands::Output& after) {
    const std::vector<std::string> list = Values(after);
    const std::string shown = Preedit(after);
    const std::string list_text = absl::StrJoin(list, " | ");

    // L1: the list while typing starts with what is shown (the whole of
    // it; romaji still being typed is not part of a candidate).
    if (IsTypingList(after) && !list.empty() && !HasAscii(shown) &&
        list[0] != shown) {
      Broken("L1 first is what is shown",
             absl::StrCat("shown ", shown, ", list ", list_text));
    }

    // L3: a writing is listed once (as it looks).
    for (size_t i = 0; i < list.size(); ++i) {
      for (size_t j = i + 1; j < list.size(); ++j) {
        if (AsItLooks(list[i]) == AsItLooks(list[j])) {
          Broken("L3 a writing is listed once",
                 absl::StrCat("list ", list_text, " (", key, ")"));
        }
      }
    }

    // L4: no writing of the reading in kana only after the first, while
    // typing and in Tab's list (F6 to F10 give them).
    const bool tab = tab_list_;
    if ((IsTypingList(after) || tab) && reading_known_) {
      const std::string reading = japanese::RomanjiToHiragana(romaji_);
      if (!HasAscii(reading)) {
        for (size_t i = 1; i < list.size(); ++i) {
          if (IsKanaOnly(list[i]) &&
              japanese::KatakanaToHiragana(list[i]) == reading) {
            Broken("L4 no kana writing after the first",
                   absl::StrCat("reading ", reading, ", list ", list_text,
                                " (", key, ")"));
          }
        }
      }
    }

    // L2: Space and Tab, from the list while typing, go from what was
    // shown to the next: the second when the first is it; else the first
    // (not seen yet), with what was shown second.
    const std::string was_shown = Preedit(before);
    if ((key == "Space" || key == "Tab") && IsTypingList(before) &&
        IsPredictionList(after) && !HasAscii(was_shown) && list.size() > 1) {
      const uint32_t focused = after.candidate_window().focused_index();
      const bool ok = (list[0] == was_shown && focused == 1) ||
                      (key == "Space" && list[1] == was_shown && focused == 0);
      if (!ok) {
        Broken(absl::StrCat("L2 ", key, " goes to the next"),
               absl::StrCat("shown ", was_shown, ", focused ", focused,
                            ", list ", list_text));
      }
      if (shown != list[focused]) {
        Broken("L2 the selected is shown",
               absl::StrCat("shown ", shown, ", selected ", list[focused]));
      }
    }

    // L5: Space's and Tab's lists keep the order of the list while typing
    // (the first two put aside: what is shown and the model's conversion).
    if ((key == "Space" || key == "Tab") && IsTypingList(before) &&
        IsPredictionList(after)) {
      const std::vector<std::string> typed = Values(before);
      int last = -1;
      for (size_t i = 1; i < typed.size(); ++i) {
        const auto it = std::find(list.begin(), list.end(), typed[i]);
        if (it == list.end() || it - list.begin() < 2) continue;
        const int at = static_cast<int>(it - list.begin());
        if (at < last) {
          Broken(absl::StrCat("L5 ", key, " keeps the order while typing"),
                 absl::StrCat("typed ", absl::StrJoin(typed, " | "),
                              "\n  list ", list_text));
        }
        last = at;
      }
    }

    // L6: Enter commits what is shown. A block being resized is shown in
    // kana for a while (redraw_after_ms), and commits its conversion
    // (live_editor.md §6).
    if (key == "Enter" && before.has_preedit() &&
        !before.has_redraw_after_ms()) {
      const std::string committed =
          after.has_result() ? after.result().value() : "";
      if (committed != was_shown) {
        Broken("L6 Enter commits what is shown",
               absl::StrCat("shown ", was_shown, ", committed ", committed));
      }
    }
  }

  std::unique_ptr<SessionHandler> handler_;
  uint64_t id_ = 0;
  commands::Output last_;
  std::vector<std::string> history_;
  std::map<std::string, int> broken_;
  // The letters typed since the input was empty, when nothing else was
  // pressed: the reading is known.
  bool reading_known_ = true;
  std::string romaji_;
  // Whether Tab's list is open (Tab, then keys that go through it).
  bool tab_list_ = false;
};

TEST_F(CandidateListRulesTest, RandomKeysKeepTheRules) {
  const std::vector<std::string> words = {
      "ueya", "ue", "ima", "imakara", "kikai", "kikaiwo", "watashi",
      "kouen", "wo",  "a",  "ka",      "n"};
  const std::vector<std::string> keys = {
      "Space", "Space", "Tab",       "Tab",    "Down",  "Up",
      "Shift Space",    "Backspace", "Enter",  "Enter", "Escape",
      "Left",  "Right", "PageDown",  "Shift Left"};
  const std::vector<int32_t> short_kana = {0, 2, 4};
  std::mt19937 random(20270102);
  for (int round = 0; round < 60; ++round) {
    SetShortKana(short_kana[round % short_kana.size()]);
    for (int step = 0; step < 40; ++step) {
      if (random() % 2 == 0) {
        for (const char c : words[random() % words.size()]) {
          Key(std::string(1, c));
        }
      } else if (random() % 8 == 0) {
        // Through a list to its end, where the prediction is expanded.
        for (int i = 0; i < 12; ++i) Key("Down");
      } else {
        Key(keys[random() % keys.size()]);
      }
    }
    Key("Escape");
    Key("Escape");
    Key("Escape");
  }
}

}  // namespace
}  // namespace mozc::zen
