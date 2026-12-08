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

#include "zen/learning/correction_detector.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "base/util.h"
#include "dictionary/dictionary_token.h"
#include "engine/commit_record.h"
#include "testing/gunit.h"
#include "zen/form/form_layer.h"
#include "zen/learning/fake_user_dictionary.h"
#include "zen/learning/learned_store.h"

namespace mozc::zen {
namespace {

using ::mozc::engine::CommitRecord;

// The words of the dictionary the corrections are detected with (where a
// run of function words may be left out: after one of them).
const FakeUserDictionary& Dictionary() {
  static const FakeUserDictionary* dictionary = [] {
    auto* d = new FakeUserDictionary();
    std::vector<dictionary::Token> words;
    for (const auto& [key, value] :
         std::vector<std::pair<const char*, const char*>>{
             {"きかい", "機会"},
             {"きかい", "機械"},
             {"せいかく", "性格"},
             {"ほしょう", "保障"},
             {"いただき", "頂き"},
             {"すべ", "全"},
             {"すべて", "全て"},
             {"いま", "今"},
             {"なんじ", "何時"},
         }) {
      words.push_back(FakeUserDictionary::Word(key, value, 1));
    }
    d->SetWords(std::move(words));
    return d;
  }();
  return *dictionary;
}

// A span shown, all of it written by the model; `model`: whether it was.
CommitRecord::Shown Shown(const char* reading, const char* surface,
                          bool model = true) {
  return {reading, surface,
          std::vector<live::Writer>(
              Util::CharsLen(surface),
              model ? live::Writer::kModel : live::Writer::kOther)};
}

CommitRecord::Committed Committed(const char* reading, const char* surface,
                                  bool chosen = true) {
  return {reading, surface, chosen};
}

// A correction as text: "reading original>chosen left2|left|right".
std::string Text(const Correction& c) {
  return c.reading + " " + c.original + ">" + c.chosen + " " +
         c.context.left2 + "|" + c.context.left + "|" + c.context.right;
}

std::vector<std::string> Texts(const CommitRecord& record) {
  std::vector<std::string> texts;
  for (const Correction& c : DetectCorrections(record, Dictionary())) {
    texts.push_back(Text(c));
  }
  return texts;
}

using Texts_ = std::vector<std::string>;

TEST(CorrectionDetectorTest, OnlyTheDifferingPartWithTheParticleMovedRight) {
  CommitRecord record;
  record.shown = {Shown("きかいを", "機会を"), Shown("とめる", "止める")};
  record.committed = {Committed("きかいを", "機械を"),
                      Committed("とめる", "止める")};
  EXPECT_EQ(Texts(record), Texts_({"きかい 機会>機械 ||をとめる"}));
}

// The sentence the correction was made in, for measuring its gap (§5): what
// was shown and the same with this correction alone made.
TEST(CorrectionDetectorTest, TheSentenceOfTheCorrectionIsKept) {
  CommitRecord record;
  record.shown = {Shown("きかいを", "機会を"), Shown("とめる", "止める")};
  record.committed = {Committed("きかいを", "機械を"),
                      Committed("とめる", "止める")};
  record.preceding_text = "さっき";
  const std::vector<Correction> corrections =
      DetectCorrections(record, Dictionary());
  ASSERT_EQ(corrections.size(), 1);
  EXPECT_EQ(corrections[0].sentence_reading, "きかいをとめる");
  EXPECT_EQ(corrections[0].sentence_original, "機会を止める");
  EXPECT_EQ(corrections[0].sentence_corrected, "機械を止める");
  EXPECT_EQ(corrections[0].sentence_left, "さっき");
}

// One span corrected, as "reading original>chosen left2|left|right".
std::string OneCorrection(const char* reading, const char* original,
                          const char* chosen) {
  CommitRecord record;
  record.shown = {Shown(reading, original)};
  record.committed = {Committed(reading, chosen)};
  const std::vector<Correction> corrections =
      DetectCorrections(record, Dictionary());
  return corrections.size() == 1 ? Text(corrections[0]) : "";
}

TEST(CorrectionDetectorTest, OnlyFunctionWordsAtTheEndAreLeftOut) {
  // Particles and auxiliaries (the one list of function words) after a
  // word (of the dictionary, with the original or the chosen surface) go
  // to the right context, the longest run of them.
  EXPECT_EQ(OneCorrection("きかいを", "機会を", "機械を"),
            "きかい 機会>機械 ||を");
  EXPECT_EQ(OneCorrection("きかいでした", "機会でした", "機械でした"),
            "きかい 機会>機械 ||でした");
  EXPECT_EQ(OneCorrection("いただきます", "いただきます", "頂きます"),
            "いただき いただき>頂き ||ます");
  // Not where the whole is a word (全て), even if its head is one too.
  EXPECT_EQ(OneCorrection("すべて", "すべて", "全て"), "すべて すべて>全て ||");
  // Not a part of a word that looks like them.
  EXPECT_EQ(OneCorrection("かもしれない", "かもしれない", "かも知れない"),
            "かもしれない かもしれない>かも知れない ||");
  // Okurigana stay.
  EXPECT_EQ(OneCorrection("きく", "聞く", "聴く"), "きく 聞く>聴く ||");
  EXPECT_EQ(OneCorrection("うまれる", "生まれる", "産まれる"),
            "うまれる 生まれる>産まれる ||");
  EXPECT_EQ(OneCorrection("かんじ", "感じ", "かんじ"), "かんじ 感じ>かんじ ||");
  // Nothing at the start.
  EXPECT_EQ(OneCorrection("おちゃ", "お茶", "おチャ"), "おちゃ お茶>おチャ ||");
}

// The widths of the form layer (docs/design_doc/form_layer.md): the texts of
// a record are canonical; a width the user chose is a correction of its own.
zen::form::FormRecord Runs(std::vector<zen::form::FormRecord::Run> runs) {
  return zen::form::FormRecord::FromRuns(std::move(runs));
}

TEST(CorrectionDetectorTest, AnotherWidthOfTheSameTextIsAFormOnlyCorrection) {
  CommitRecord record;
  record.shown = {Shown("こんぴゅーた", "コンピュータ")};
  record.committed = {Committed("こんぴゅーた", "コンピュータ")};
  record.committed[0].forms = Runs({{0, 6}});  // F8: half-width katakana
  const std::vector<Correction> corrections =
      DetectCorrections(record, Dictionary());
  ASSERT_EQ(corrections.size(), 1u);
  EXPECT_EQ(corrections[0].original, "コンピュータ");
  EXPECT_EQ(corrections[0].chosen, "コンピュータ");
  EXPECT_TRUE(corrections[0].original_forms.empty());
  EXPECT_EQ(corrections[0].chosen_forms, Runs({{0, 6}}));
}

TEST(CorrectionDetectorTest, TheSameWidthIsNoCorrection) {
  CommitRecord record;
  record.shown = {Shown("にせんにじゅうろくねん", "2026年")};
  record.shown[0].forms = Runs({{0, 4}});
  record.committed = {Committed("にせんにじゅうろくねん", "2026年")};
  record.committed[0].forms = Runs({{0, 4}});
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());
}

TEST(CorrectionDetectorTest, TheWidthIsComparedWhereTheTextIsTheSame) {
  CommitRecord record;
  // Shown in full-width digits, committed in half-width: a form-only
  // correction of the width the user wanted, not of the text.
  record.shown = {Shown("にせんにじゅうろくねん", "2026年")};
  record.shown[0].forms = Runs({{0, 4}});
  record.committed = {Committed("にせんにじゅうろくねん", "2026年")};
  const std::vector<Correction> corrections =
      DetectCorrections(record, Dictionary());
  ASSERT_EQ(corrections.size(), 1u);
  EXPECT_EQ(corrections[0].original_forms, Runs({{0, 4}}));
  EXPECT_TRUE(corrections[0].chosen_forms.empty());
}

TEST(CorrectionDetectorTest, AChangedTextCarriesItsWidths) {
  CommitRecord record;
  record.shown = {Shown("あぎ", "アギ")};
  record.committed = {Committed("あぎ", "agi")};
  record.committed[0].forms = Runs({{0, 3}});  // ａｇｉ
  const std::vector<Correction> corrections =
      DetectCorrections(record, Dictionary());
  ASSERT_EQ(corrections.size(), 1u);
  EXPECT_EQ(corrections[0].chosen, "agi");
  EXPECT_EQ(corrections[0].chosen_forms, Runs({{0, 3}}));
}

TEST(CorrectionDetectorTest, NothingWhereTheCommitIsWhatWasShown) {
  CommitRecord record;
  record.shown = {Shown("こうじょうの", "工場の"), Shown("きかいを", "機械を")};
  record.committed = {Committed("こうじょうの", "工場の"),
                      Committed("きかいを", "機械を")};
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());
}

TEST(CorrectionDetectorTest, ACutInsideASpanShown) {
  // The live editor's block cut inside the machine's span: S0 is cut at the
  // committed span's boundary.
  CommitRecord record;
  record.source = CommitRecord::Source::kLiveEditor;
  record.shown = {Shown("こうじょうのきかいを", "工場の機会を")};
  record.committed = {Committed("こうじょうの", "工場の", false),
                      Committed("きかいを", "機械を")};
  record.following = "とめる";
  const std::vector<Correction> corrections = DetectCorrections(record, Dictionary());
  ASSERT_EQ(corrections.size(), 1);
  EXPECT_EQ(Text(corrections[0]), "きかい 機会>機械 |工場の|をとめる");
  EXPECT_EQ(corrections[0].source, CommitRecord::Source::kLiveEditor);
}

TEST(CorrectionDetectorTest, NothingWhereACharacterShownCrossesTheCut) {
  CommitRecord record;
  record.shown = {Shown("たけ", "竹")};
  record.committed = {Committed("た", "田"), Committed("け", "毛")};
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());
}

TEST(CorrectionDetectorTest, NothingWhereACharacterIsNotTheModels) {
  CommitRecord record;
  // A user dictionary word put back (or Mozc's conversion shown, kana
  // appended, ...).
  record.shown = {Shown("きかいを", "機会を", /*model=*/false)};
  record.committed = {Committed("きかいを", "機械を")};
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());

  // Only the last character not the model's: the span touches it.
  record.shown = {Shown("きかいを", "機会を")};
  record.shown[0].writer.back() = live::Writer::kOther;
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());

  // Not the model's next to it: only the span that touches it is left out.
  record.shown = {Shown("きかいを", "機会を"),
                  Shown("とめる", "トメル", /*model=*/false)};
  record.committed = {Committed("きかいを", "機械を"),
                      Committed("とめる", "止める")};
  EXPECT_EQ(Texts(record), Texts_({"きかい 機会>機械 ||をとめる"}));

  // Provenance of another length: none of it.
  record.shown = {Shown("きかいを", "機会を")};
  record.shown[0].writer.pop_back();
  record.committed = {Committed("きかいを", "機械を")};
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());
}

TEST(CorrectionDetectorTest, NothingForBlocksNotChosen) {
  CommitRecord record;
  record.shown = {Shown("きかいを", "機会を")};
  record.committed = {Committed("きかいを", "機械を", /*chosen=*/false)};
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());
}

TEST(CorrectionDetectorTest, NothingWhereTheReadingsDiffer) {
  CommitRecord record;
  record.shown = {Shown("きかいを", "機会を")};
  record.committed = {Committed("きかいが", "機械が")};
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());
  // Committed beyond what was shown.
  record.committed = {Committed("きかいをと", "機械をと")};
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());
}

TEST(CorrectionDetectorTest, TheRestOfWhatWasShownAfterAnEarlierCommit) {
  CommitRecord record;
  record.shown = {Shown("わたしの", "私の"), Shown("きかいを", "機会を")};
  record.shown_offset = 4;
  record.committed = {Committed("きかいを", "機械を")};
  record.following = "なおす";
  EXPECT_EQ(Texts(record), Texts_({"きかい 機会>機械 ||をなおす"}));

  // An offset inside a span shown: cut there.
  record.shown = {Shown("わたしのきかいを", "私の機会を")};
  EXPECT_EQ(Texts(record), Texts_({"きかい 機会>機械 ||をなおす"}));
}

TEST(CorrectionDetectorTest, TheLeftContext) {
  CommitRecord record;
  record.shown = {Shown("いい", "いい"), Shown("きかいが", "機会が")};
  record.committed = {Committed("いい", "いい"), Committed("きかいが", "機械が")};
  record.following = "あれば";
  record.history = {"今日は", "また"};

  // The history where the text before still ends with it.
  record.preceding_text = "今日はまた";
  EXPECT_EQ(Texts(record), Texts_({"きかい 機会>機械 また|いい|があれば"}));
  // Only its last span.
  record.preceding_text = "明日もまた";
  EXPECT_EQ(Texts(record), Texts_({"きかい 機会>機械 また|いい|があれば"}));
  // One span: nothing left out (いい機会 is not a word).
  record.committed = {Committed("いいきかいが", "いい機械が")};
  record.shown = {Shown("いいきかいが", "いい機会が")};
  EXPECT_EQ(Texts(record), Texts_({"いいきかいが いい機会が>いい機械が |また|あれば"}));
  // Both.
  record.preceding_text = "今日はまた";
  EXPECT_EQ(Texts(record),
            Texts_({"いいきかいが いい機会が>いい機械が 今日は|また|あれば"}));
  // Another field (the text before is not what was committed): none.
  record.preceding_text = "こんにちは";
  EXPECT_EQ(Texts(record), Texts_({"いいきかいが いい機会が>いい機械が ||あれば"}));
  record.preceding_text.clear();
  EXPECT_EQ(Texts(record), Texts_({"いいきかいが いい機会が>いい機械が ||あれば"}));
}

TEST(CorrectionDetectorTest, EverySpanThatDiffers) {
  CommitRecord record;
  record.shown = {Shown("せいかくな", "性格な"), Shown("ほしょうを", "保障を"),
                  Shown("する", "する")};
  record.committed = {Committed("せいかくな", "正確な"),
                      Committed("ほしょうを", "保証を"),
                      Committed("する", "する")};
  EXPECT_EQ(Texts(record),
            Texts_({"せいかく 性格>正確 ||なほしょうをする",
                    "ほしょう 保障>保証 |正確な|をする"}));
}

}  // namespace

TEST(CorrectionDetectorTest, AWordCorrectedBeforeAnotherOfKanjiIsFound) {
  // 今何時 shown as one span: the alignment cannot place the cut inside the
  // run of kanji, the words of the dictionary can (いま 今 | なんじ 何時).
  CommitRecord record;
  record.shown = {Shown("いまなんじ？", "今何時？")};
  record.committed = {Committed("いま", "いま"),
                      Committed("なんじ？", "何時？", false)};
  EXPECT_EQ(Texts(record), Texts_({"いま 今>いま ||なんじ？"}));

  // Both corrected: both found.
  record.committed = {Committed("いま", "いま"), Committed("なんじ？", "なにじ？")};
  EXPECT_EQ(Texts(record).size(), 2);

  // Not where the words do not say where the cut is (no word of the
  // dictionary at it): nothing is learned.
  CommitRecord unknown;
  unknown.shown = {Shown("あおぞら", "青空")};
  unknown.committed = {Committed("あお", "蒼"), Committed("ぞら", "ぞら", false)};
  EXPECT_TRUE(Texts(unknown).empty());
}

TEST(CorrectionDetectorTest, AReadingTheGateLeftInKanaIsCorrected) {
  // XSmall: かな漢字 shown as かなかんじ (the confidence gate: the beam did
  // not agree), the rest the model's; the user commits the whole as the
  // candidate かな漢字変換. What he corrects is the model's hesitation: the
  // correction is there, and the model never wrote the original.
  CommitRecord record;
  record.shown = {Shown("らいぶ", "ライブ"),
                  Shown("かなかんじ", "かなかんじ", /*model=*/false),
                  Shown("へんかん", "変換")};
  record.committed = {Committed("らいぶ", "ライブ"),
                      Committed("かなかんじへんかん", "かな漢字変換")};
  const std::vector<Correction> corrections =
      DetectCorrections(record, Dictionary());
  ASSERT_EQ(corrections.size(), 1);
  // 変換 was the model's and is the same: the context, not the correction.
  EXPECT_EQ(Text(corrections[0]), "かなかんじ かなかんじ>かな漢字 |ライブ|へんかん");
  EXPECT_TRUE(corrections[0].unconverted);

  // The same span written by the model in kana is the model's own: no flag.
  record.shown[1] = Shown("かなかんじ", "かなかんじ");
  const std::vector<Correction> written =
      DetectCorrections(record, Dictionary());
  ASSERT_EQ(written.size(), 1);
  EXPECT_FALSE(written[0].unconverted);

  // Not a reading left as it is: kanji of another's (Mozc's, a user
  // dictionary word's) are not the model's to be corrected.
  record.shown[1] = Shown("かなかんじ", "仮名漢字", /*model=*/false);
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());
}

TEST(CorrectionDetectorTest, ACandidateOfTheWholeAcrossAWordShownAsOne) {
  // Small: 自動化な漢字変換 shown as one span (the alignment cannot cut the
  // run of kanji), the candidate chosen from the list of the whole is cut
  // by Mozc's segments じどう|かなかんじ|へんかん. The spans that end the
  // same as what was shown are context, the rest is the correction.
  CommitRecord record;
  record.shown = {Shown("AIに", "AIに"), Shown("よる", "よる"),
                  Shown("じどうかなかんじへんかん", "自動化な漢字変換")};
  record.committed = {Committed("AIに", "AIに"), Committed("よる", "よる"),
                      Committed("じどう", "自動"),
                      Committed("かなかんじ", "かな漢字"),
                      Committed("へんかん", "変換")};
  EXPECT_EQ(Texts(record), Texts_({"かなかんじ 化な漢字>かな漢字 よる|自動|へんかん"}));

  // One of them not chosen (the editor's kana of a cut inside a run of
  // kanji): nothing of it.
  record.committed[3].chosen = false;
  EXPECT_TRUE(Texts(record).empty());

  // Nothing the same at the ends: all of it.
  record.committed = {Committed("AIに", "AIに"), Committed("よる", "よる"),
                      Committed("じどう", "事同"),
                      Committed("かなかんじ", "かな漢字"),
                      Committed("へんかん", "返還")};
  EXPECT_EQ(Texts(record),
            Texts_({"じどうかなかんじへんかん 自動化な漢字変換>事同かな漢字返還 AIに|よる|"}));
}

TEST(CorrectionDetectorTest, AnAcceptedOutputIsNoCorrectionAndSoNeverCounts) {
  // What was shown and committed unchanged is no error: nothing is recorded
  // (so no count goes up either, §5).
  CommitRecord record;
  record.shown = {Shown("いま", "いま"), Shown("やってます", "やってます")};
  record.committed = {Committed("いま", "いま"), Committed("やってます", "やってます")};
  EXPECT_TRUE(Texts(record).empty());
}

// The right context is what follows in the reading as far as it reaches
// (12 characters), not the next span only: two sentences that differ after
// the next span are two contexts (ほんこんはいいまち, ほんこんはいいげいにん).
TEST(CorrectionDetectorTest, TheRightContextReachesBeyondTheNextSpan) {
  CommitRecord record;
  record.shown = {Shown("ほんこん", "香港"), Shown("はいい", "はいい"),
                  Shown("げいにん", "芸人")};
  record.committed = {Committed("ほんこん", "ホンコン"),
                      Committed("はいい", "はいい"),
                      Committed("げいにん", "芸人")};
  EXPECT_EQ(Texts(record), Texts_({"ほんこん 香港>ホンコン ||はいいげいにん"}));
  record.following = "です";
  EXPECT_EQ(Texts(record),
            Texts_({"ほんこん 香港>ホンコン ||はいいげいにんです"}));
}

// The context tree (zenz_learning.md section 10.3): a correction carries the
// bag of words of its sentence, its own reading left out, and two sentences
// that differ beyond the right context have different bags.
TEST(CorrectionDetectorTest, ACorrectionCarriesTheWordsOfItsSentence) {
  auto bag = [](const char* tail) {
    const std::string rest =
        std::string("はきのうのまえにみたあのおもしろい") + tail;
    CommitRecord record;
    record.shown = {Shown("ほんこん", "香港"), Shown(rest.c_str(), rest.c_str())};
    record.committed = {Committed("ほんこん", "ホンコン"),
                        Committed(rest.c_str(), rest.c_str())};
    const std::vector<Correction> corrections =
        DetectCorrections(record, Dictionary());
    return corrections.empty() ? std::vector<uint32_t>()
                               : corrections[0].context.words;
  };
  const std::vector<uint32_t> geininn = bag("げいにん");
  const std::vector<uint32_t> machi = bag("まち");
  EXPECT_FALSE(geininn.empty());
  EXPECT_TRUE(std::is_sorted(geininn.begin(), geininn.end()));
  EXPECT_NE(geininn, machi);
  // What the two sentences have in common is most of the bag.
  EXPECT_GT(zenz::SharedWords(geininn, machi), geininn.size() / 2);
  // The unit's own reading is in none of it: no trigram of ほんこん, and none
  // over its edge.
  EXPECT_TRUE(zenz::SharedWords(geininn, zenz::ReadingGrams("ほんこんは", "")) ==
              0);
}

// What wrote part of a span shown (the learning's own output) and the
// user did not keep is a loss for it (§5.2).
CommitRecord::Shown AppliedShown(const char* reading, const char* surface,
                                 size_t begin, size_t length,
                                 const zenz::AppliedRef& unit) {
  CommitRecord::Shown shown = Shown(reading, surface);
  shown.applied.assign(Util::CharsLen(surface), nullptr);
  for (size_t i = begin; i < begin + length; ++i) shown.applied[i] = unit;
  return shown;
}

zenz::AppliedRef HongKong() {
  return std::make_shared<zenz::AppliedUnit>(
      zenz::AppliedUnit{"ほんこん", "ホンコン", "香港"});
}

// A loss is counted in the context its unit's win was counted in: the bag of
// the sentence is made without the reading of the unit that lost, not that
// of the correction around it (the whole reading when the whole was
// corrected: its bag would be empty and the loss would be a context of its
// own).
TEST(CorrectionDetectorTest, TheBagOfALossLeavesOutTheLostUnitsReading) {
  const zenz::AppliedRef unit = std::make_shared<zenz::AppliedUnit>(
      zenz::AppliedUnit{"いま", "いま", "今"});
  CommitRecord record;
  record.shown = {AppliedShown("いまなんじですか", "いま何時ですか", 0, 2, unit)};
  record.committed = {Committed("いまなんじですか", "今何時ですか")};
  const std::vector<Correction> corrections =
      DetectCorrections(record, Dictionary());
  ASSERT_EQ(corrections.size(), 1);
  ASSERT_EQ(corrections[0].lost_context.size(), 1);
  EXPECT_EQ(corrections[0].lost_context[0].words,
            zenz::ReadingGrams("いまなんじですか", "いま"));
  EXPECT_FALSE(corrections[0].lost_context[0].words.empty());
  // The correction's own bag leaves out its own reading: all of it here.
  EXPECT_TRUE(corrections[0].context.words.empty());
}

TEST(CorrectionDetectorTest, WhatTheLearningWroteAndTheUserChangedIsALoss) {
  const zenz::AppliedRef unit = HongKong();
  CommitRecord record;
  record.shown = {AppliedShown("ほんこんはいいげいにん", "香港はいい芸人", 0, 2,
                               unit)};
  record.committed = {Committed("ほんこんはいいげいにん", "ホンコンはいい芸人")};
  const std::vector<Correction> corrections =
      DetectCorrections(record, Dictionary());
  ASSERT_EQ(corrections.size(), 1);
  ASSERT_EQ(corrections[0].lost.size(), 1);
  EXPECT_EQ(corrections[0].lost[0], unit);
}

// The loss is counted where the unit wrote, in its own context (what
// follows its reading), the one its win was counted in, not in that of the
// correction around it: あず→アズ won with にゃんぺろぺろ after it, and
// lost there when the user made アズニャン into あずにゃん (the live editor
// commits blocks the shown spans are cut by, the unit's text in one of them).
TEST(CorrectionDetectorTest, ALossIsCountedInTheContextOfTheUnit) {
  const zenz::AppliedRef unit = std::make_shared<zenz::AppliedUnit>(
      zenz::AppliedUnit{"あず", "あず", "アズ"});
  CommitRecord record;
  record.shown = {AppliedShown("あず", "アズ", 0, 2, unit),
                  Shown("にゃん", "ニャン"), Shown("ぺろぺろ", "ペロペロ")};
  record.committed = {Committed("あずにゃん", "あずにゃん"),
                      Committed("ぺろぺろ", "ペロペロ", false)};
  const std::vector<Correction> corrections =
      DetectCorrections(record, Dictionary());
  ASSERT_EQ(corrections.size(), 1);
  EXPECT_EQ(corrections[0].original, "アズニャン");
  EXPECT_EQ(corrections[0].context.right, "ぺろぺろ");
  ASSERT_EQ(corrections[0].lost.size(), 1);
  EXPECT_EQ(corrections[0].lost[0], unit);
  ASSERT_EQ(corrections[0].lost_context.size(), 1);
  EXPECT_EQ(corrections[0].lost_context[0].right, "にゃんぺろぺろ");
}

TEST(CorrectionDetectorTest, WhatTheLearningWroteAndTheUserKeptIsNotLost) {
  const zenz::AppliedRef unit = HongKong();
  CommitRecord record;
  record.shown = {AppliedShown("ほんこんはいいげいにん", "香港はいい芸人", 0, 2,
                               unit)};
  // Another part of the span is corrected; 香港 stays.
  record.committed = {Committed("ほんこんはいいげいにん", "香港はいい芸に")};
  const std::vector<Correction> corrections =
      DetectCorrections(record, Dictionary());
  ASSERT_EQ(corrections.size(), 1);
  EXPECT_TRUE(corrections[0].lost.empty());
}

TEST(CorrectionDetectorTest, NoLossWhereNothingWasCorrected) {
  CommitRecord record;
  record.shown = {
      AppliedShown("ほんこんはいいまち", "香港はいい街", 0, 2, HongKong())};
  record.committed = {Committed("ほんこんはいいまち", "香港はいい街")};
  EXPECT_TRUE(DetectCorrections(record, Dictionary()).empty());
}

}  // namespace mozc::zen
