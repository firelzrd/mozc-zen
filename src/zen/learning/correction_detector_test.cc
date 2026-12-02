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
#include <string>
#include <vector>

#include "base/util.h"
#include "engine/commit_record.h"
#include "testing/gunit.h"
#include "zen/learning/learned_store.h"

namespace mozc::zen {
namespace {

using ::mozc::engine::CommitRecord;

// A span shown, all of it written by the model; `model`: whether it was.
CommitRecord::Shown Shown(const char* reading, const char* surface,
                          bool model = true) {
  return {reading, surface,
          std::vector<bool>(Util::CharsLen(surface), model)};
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
  for (const Correction& c : DetectCorrections(record)) {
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

// One span corrected, as "reading original>chosen left2|left|right".
std::string OneCorrection(const char* reading, const char* original,
                          const char* chosen) {
  CommitRecord record;
  record.shown = {Shown(reading, original)};
  record.committed = {Committed(reading, chosen)};
  const std::vector<Correction> corrections = DetectCorrections(record);
  return corrections.size() == 1 ? Text(corrections[0]) : "";
}

TEST(CorrectionDetectorTest, OnlyFunctionWordsAtTheEndAreLeftOut) {
  // Particles and auxiliaries (the one list of function words) go to the
  // right context, the longest run of them.
  EXPECT_EQ(OneCorrection("きかいを", "機会を", "機械を"),
            "きかい 機会>機械 ||を");
  EXPECT_EQ(OneCorrection("きかいでした", "機会でした", "機械でした"),
            "きかい 機会>機械 ||でした");
  EXPECT_EQ(OneCorrection("かもしれない", "かもしれない", "かも知れない"),
            "かもしれ かもしれ>かも知れ ||ない");
  // Okurigana stay.
  EXPECT_EQ(OneCorrection("きく", "聞く", "聴く"), "きく 聞く>聴く ||");
  EXPECT_EQ(OneCorrection("うまれる", "生まれる", "産まれる"),
            "うまれる 生まれる>産まれる ||");
  EXPECT_EQ(OneCorrection("かんじ", "感じ", "かんじ"), "かんじ 感じ>かんじ ||");
  // Nothing at the start.
  EXPECT_EQ(OneCorrection("おちゃ", "お茶", "おチャ"), "おちゃ お茶>おチャ ||");
  // Each side keeps a character.
  EXPECT_EQ(OneCorrection("かな", "かな", "カな"), "か か>カ ||な");
}

TEST(CorrectionDetectorTest, NothingWhereTheCommitIsWhatWasShown) {
  CommitRecord record;
  record.shown = {Shown("こうじょうの", "工場の"), Shown("きかいを", "機械を")};
  record.committed = {Committed("こうじょうの", "工場の"),
                      Committed("きかいを", "機械を")};
  EXPECT_TRUE(DetectCorrections(record).empty());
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
  const std::vector<Correction> corrections = DetectCorrections(record);
  ASSERT_EQ(corrections.size(), 1);
  EXPECT_EQ(Text(corrections[0]), "きかい 機会>機械 |工場の|をとめる");
  EXPECT_EQ(corrections[0].source, CommitRecord::Source::kLiveEditor);
}

TEST(CorrectionDetectorTest, NothingWhereACharacterShownCrossesTheCut) {
  CommitRecord record;
  record.shown = {Shown("たけ", "竹")};
  record.committed = {Committed("た", "田"), Committed("け", "毛")};
  EXPECT_TRUE(DetectCorrections(record).empty());
}

TEST(CorrectionDetectorTest, NothingWhereACharacterIsNotTheModels) {
  CommitRecord record;
  // A user dictionary word put back (or Mozc's conversion shown, kana
  // appended, ...).
  record.shown = {Shown("きかいを", "機会を", /*model=*/false)};
  record.committed = {Committed("きかいを", "機械を")};
  EXPECT_TRUE(DetectCorrections(record).empty());

  // Only the last character not the model's: the span touches it.
  record.shown = {Shown("きかいを", "機会を")};
  record.shown[0].by_model.back() = false;
  EXPECT_TRUE(DetectCorrections(record).empty());

  // Not the model's next to it: only the span that touches it is left out.
  record.shown = {Shown("きかいを", "機会を"), Shown("とめる", "とめる", false)};
  record.committed = {Committed("きかいを", "機械を"),
                      Committed("とめる", "止める")};
  EXPECT_EQ(Texts(record), Texts_({"きかい 機会>機械 ||をとめる"}));

  // Provenance of another length: none of it.
  record.shown = {Shown("きかいを", "機会を")};
  record.shown[0].by_model.pop_back();
  record.committed = {Committed("きかいを", "機械を")};
  EXPECT_TRUE(DetectCorrections(record).empty());
}

TEST(CorrectionDetectorTest, NothingForBlocksNotChosen) {
  CommitRecord record;
  record.shown = {Shown("きかいを", "機会を")};
  record.committed = {Committed("きかいを", "機械を", /*chosen=*/false)};
  EXPECT_TRUE(DetectCorrections(record).empty());
}

TEST(CorrectionDetectorTest, NothingWhereTheReadingsDiffer) {
  CommitRecord record;
  record.shown = {Shown("きかいを", "機会を")};
  record.committed = {Committed("きかいが", "機械が")};
  EXPECT_TRUE(DetectCorrections(record).empty());
  // Committed beyond what was shown.
  record.committed = {Committed("きかいをと", "機械をと")};
  EXPECT_TRUE(DetectCorrections(record).empty());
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
  // One span (nothing left out at its start).
  record.committed = {Committed("いいきかいが", "いい機械が")};
  record.shown = {Shown("いいきかいが", "いい機会が")};
  EXPECT_EQ(Texts(record), Texts_({"いいきかい いい機会>いい機械 |また|があれば"}));
  // Both.
  record.preceding_text = "今日はまた";
  EXPECT_EQ(Texts(record),
            Texts_({"いいきかい いい機会>いい機械 今日は|また|があれば"}));
  // Another field (the text before is not what was committed): none.
  record.preceding_text = "こんにちは";
  EXPECT_EQ(Texts(record), Texts_({"いいきかい いい機会>いい機械 ||があれば"}));
  record.preceding_text.clear();
  EXPECT_EQ(Texts(record), Texts_({"いいきかい いい機会>いい機械 ||があれば"}));
}

TEST(CorrectionDetectorTest, EverySpanThatDiffers) {
  CommitRecord record;
  record.shown = {Shown("せいかくな", "性格な"), Shown("ほしょうを", "保障を"),
                  Shown("する", "する")};
  record.committed = {Committed("せいかくな", "正確な"),
                      Committed("ほしょうを", "保証を"),
                      Committed("する", "する")};
  EXPECT_EQ(Texts(record),
            Texts_({"せいかく 性格>正確 ||なほしょうを",
                    "ほしょう 保障>保証 |正確な|をする"}));
}

}  // namespace
}  // namespace mozc::zen
