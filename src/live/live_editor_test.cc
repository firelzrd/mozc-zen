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


#include "live/live_driver.h"
#include "live/live_editor.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "base/util.h"
#include "testing/gunit.h"

namespace mozc {
namespace live {
namespace {

// Converts by a small table of words (longest first), other characters as
// they are; "ready" decides whether Display has its result at once. The
// fixed parts are kept as asked only with "keep_fixed" (the editor must keep
// its voice blocks either way).
class FakeProvider : public ConversionProvider {
 public:
  std::optional<std::vector<Span>> Display(
      const std::string& left, const std::string& reading,
      const std::vector<FixedSpan>& fixed) override {
    ++display_calls;
    last_fixed = fixed;
    if (!ready) return std::nullopt;
    return ConvertAround(reading, fixed);
  }
  std::optional<std::vector<Span>> Peek(
      const std::string& left, const std::string& reading,
      const std::vector<FixedSpan>& fixed) override {
    if (!ready && !peek_ready) return std::nullopt;
    return ConvertAround(reading, fixed);
  }
  std::vector<std::string> Candidates(const std::string& left,
                                      const std::string& reading,
                                      const bool words_first) override {
    std::string top;
    for (const Span& span : Convert(reading)) top += span.display;
    std::vector<std::string> out = {top};
    if (top != reading) out.push_back(reading);
    out.push_back(reading + "*");
    // The user dictionary's word of the reading, first when asked.
    if (const auto it = user_words.find(reading); it != user_words.end()) {
      out.insert(words_first ? out.begin() : out.end(), it->second);
    }
    return out;
  }

  std::vector<Span> ConvertAround(const std::string& reading,
                                  const std::vector<FixedSpan>& fixed) const {
    if (!keep_fixed) return Convert(reading);
    std::vector<Span> spans;
    size_t pos = 0;
    for (const FixedSpan& f : fixed) {
      if (f.start > pos) {
        for (Span& s : Convert(
                 std::string(Util::Utf8SubString(reading, pos, f.start - pos)))) {
          spans.push_back(std::move(s));
        }
      }
      spans.push_back({f.reading, f.display, Origin::kMachine});
      pos = f.start + Util::CharsLen(f.reading);
    }
    for (Span& s : Convert(std::string(Util::Utf8SubString(reading, pos)))) {
      spans.push_back(std::move(s));
    }
    return spans;
  }

  std::vector<Span> Convert(const std::string& reading) const {
    std::vector<Span> spans;
    const std::vector<std::string> chars =
        Util::SplitStringToUtf8Chars(reading);
    size_t i = 0;
    while (i < chars.size()) {
      size_t best = 0;
      std::string value;
      for (const auto& [key, word] : words) {
        const std::vector<std::string> k = Util::SplitStringToUtf8Chars(key);
        if (k.size() > best && i + k.size() <= chars.size() &&
            std::equal(k.begin(), k.end(), chars.begin() + i)) {
          best = k.size();
          value = word;
        }
      }
      if (best == 0) {
        spans.push_back({chars[i], chars[i], Origin::kMachine});
        ++i;
        continue;
      }
      std::string key;
      for (size_t j = 0; j < best; ++j) key += chars[i + j];
      spans.push_back({key, value, Origin::kMachine});
      i += best;
    }
    return spans;
  }

  std::map<std::string, std::string> words = {
      {"わたし", "私"}, {"の", "の"},       {"なまえ", "名前"},
      {"は", "は"},     {"なかの", "中野"}, {"です", "です"},
      {"けん", "県"},   {"こう", "校"},     {"けんこう", "健康"},
      {"しの", "死の"}};
  std::map<std::string, std::string> user_words;
  bool ready = true;
  bool keep_fixed = true;
  // Displays asked for before are ready (Peek()), the latest not.
  bool peek_ready = false;
  int display_calls = 0;
  std::vector<FixedSpan> last_fixed;
};

// A voice block (voice_segments.md): as recognized, or a user dictionary
// word put on it.
Span Voice(const std::string& reading, const std::string& display,
           const std::string& asr = "") {
  Span span{reading, display, asr.empty() ? Origin::kSpoken : Origin::kWord};
  span.asr = asr.empty() ? display : asr;
  return span;
}

std::string Joined(const LiveEditor& editor) {
  std::string out;
  for (const auto& segment : editor.GetView().segments) {
    if (!out.empty()) out += "|";
    out += segment.text;
  }
  return out;
}

class LiveEditorTest : public ::testing::Test {
 protected:
  // Starts with the conversion of `reading` shown, the cut after `cut`.
  void StartWith(const std::string& reading, size_t cut) {
    editor_.Start(provider_.Convert(reading), "", cut);
    driver_.Run(false);
    reading_ = reading;
    Check();
  }
  void Check() {
    if (editor_.active()) {
      EXPECT_EQ(editor_.CheckInvariants(reading_), "");
    }
  }
  // An edit through the composer: the new reading.
  bool Edit(const std::string& reading) {
    reading_ = reading;
    const bool on = editor_.SetReading(reading);
    driver_.Run(false);
    Check();
    return on;
  }
  // The operations, run by the driver as the session does.
  bool MoveCut(int direction, bool repeat) {
    const bool done = editor_.MoveCut(direction, repeat);
    driver_.Run(repeat);
    return done;
  }
  // `repeat` is true by default: the tests that are not about wrapping
  // around stop at the ends.
  bool MoveBlock(int direction, bool repeat = true) {
    const bool done = editor_.MoveBlock(direction, repeat);
    driver_.Run(false);
    return done;
  }
  bool Convert(int direction) {
    const bool done = editor_.Convert(direction);
    driver_.Run(false);
    return done;
  }
  bool CutToStart() {
    const bool done = editor_.CutToStart();
    driver_.Run(false);
    return done;
  }
  bool CutToEnd() {
    const bool done = editor_.CutToEnd();
    driver_.Run(false);
    return done;
  }
  LiveEditor::Committed Commit() {
    LiveEditor::Committed committed = editor_.Commit();
    driver_.Run(false);
    return committed;
  }
  LiveEditor::Committed CommitAll() {
    LiveEditor::Committed committed = editor_.CommitAll();
    driver_.Run(false);
    return committed;
  }
  // Runs random operations (Enter: Commit() if `to_block`, else
  // CommitAll()) and checks the rules after each.
  void RunRandomOperations(bool to_block);
  // A background update came.
  bool Refresh() { return driver_.OnBackgroundUpdate(); }

  FakeProvider provider_;
  LiveEditor editor_;
  LiveDriver driver_{&editor_, &provider_};
  std::string reading_;
};

TEST_F(LiveEditorTest, StartKeepsWhatWasShown) {
  StartWith("わたしのなまえはなかのです", 3);
  EXPECT_EQ(editor_.phase(), Phase::kCutting);
  // The block before the cut as its reading; the rest as converted.
  EXPECT_EQ(Joined(editor_), "わたし|の|名前|は|中野|です");
  EXPECT_EQ(editor_.GetView().cursor, 3);
  EXPECT_TRUE(editor_.GetView().show_guide);
}

TEST_F(LiveEditorTest, MoveCutKeepsTheRestShownUntilConverted) {
  StartWith("わたしのなまえはなかのです", 3);
  provider_.ready = false;
  ASSERT_TRUE(MoveCut(-1, false));
  Check();
  // The character given back in kana, the rest as it was.
  EXPECT_EQ(Joined(editor_), "わた|しの|名前|は|中野|です");
  provider_.ready = true;
  EXPECT_TRUE(Refresh());
  Check();
  EXPECT_EQ(Joined(editor_), "わた|死の|名前|は|中野|です");
}

TEST_F(LiveEditorTest, WrapsAroundOnAFreshPressStopsOnRepeat) {
  StartWith("けんこう", 4);
  EXPECT_TRUE(MoveCut(+1, /*repeat=*/true));
  EXPECT_EQ(Joined(editor_), "けんこう");
  EXPECT_TRUE(MoveCut(+1, /*repeat=*/false));
  Check();
  // Before the first character: the whole reading after the cut.
  EXPECT_EQ(editor_.CutPosition(), 0);
  EXPECT_EQ(Joined(editor_), "健康");
  EXPECT_TRUE(MoveCut(-1, /*repeat=*/true));
  EXPECT_EQ(editor_.CutPosition(), 0);
  EXPECT_TRUE(MoveCut(-1, /*repeat=*/false));
  EXPECT_EQ(editor_.CutPosition(), 4);
  Check();
}

TEST_F(LiveEditorTest, BlockMoveWrapsAroundOnAFreshPressStopsOnRepeat) {
  editor_.StartMoving(provider_.Convert("わたしのなまえ"), "", -1);
  driver_.Run(false);
  reading_ = "わたしのなまえ";
  const int last = static_cast<int>(editor_.blocks().size()) - 1;
  ASSERT_GT(last, 0);
  for (int i = 0; i <= last; ++i) ASSERT_TRUE(MoveBlock(-1, /*repeat=*/true));
  EXPECT_EQ(editor_.phase(), Phase::kMoving);
  EXPECT_EQ(editor_.focus(), 0);
  // A repeat stops at the first block.
  EXPECT_TRUE(MoveBlock(-1, /*repeat=*/true));
  EXPECT_EQ(editor_.focus(), 0);
  // A fresh press wraps around to the last.
  EXPECT_TRUE(MoveBlock(-1, /*repeat=*/false));
  Check();
  EXPECT_EQ(editor_.phase(), Phase::kMoving);
  EXPECT_EQ(editor_.focus(), last);
  EXPECT_TRUE(editor_.GetView().candidates.empty());
  // A repeat stops at the last block, a fresh press wraps to the first.
  EXPECT_TRUE(MoveBlock(+1, /*repeat=*/true));
  EXPECT_EQ(editor_.focus(), last);
  EXPECT_TRUE(MoveBlock(+1, /*repeat=*/false));
  Check();
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_EQ(Joined(editor_), "私|の|名前");
}

TEST_F(LiveEditorTest, BlockMoveWrapsFromTheCutAndStaysOnASingleBlock) {
  StartWith("わたしのなまえはなかのです", 3);
  ASSERT_TRUE(MoveBlock(+1, false));
  EXPECT_EQ(editor_.focus(), 1);
  // The cut at the start (an empty block): leaving it to the left wraps.
  editor_.Cancel();
  StartWith("わたしのなまえはなかのです", 0);
  ASSERT_EQ(editor_.phase(), Phase::kCutting);
  const std::string reading = editor_.Reading();
  ASSERT_TRUE(MoveBlock(-1, /*repeat=*/false));
  Check();
  EXPECT_EQ(editor_.phase(), Phase::kMoving);
  EXPECT_EQ(editor_.focus(), static_cast<int>(editor_.blocks().size()) - 1);
  EXPECT_EQ(editor_.Reading(), reading);
  // A single block stays, wrapping or not.
  editor_.Cancel();
  editor_.StartMoving(provider_.Convert("なまえ"), "", -1);
  driver_.Run(false);
  reading_ = "なまえ";
  ASSERT_TRUE(MoveBlock(+1, false));
  ASSERT_EQ(editor_.blocks().size(), 1);
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_TRUE(MoveBlock(+1, false));
  EXPECT_TRUE(MoveBlock(-1, false));
  EXPECT_EQ(editor_.focus(), 0);
  Check();
}

TEST_F(LiveEditorTest, EnterTwiceCommitsWhatIsShown) {
  StartWith("けんこう", 2);
  ASSERT_TRUE(Convert(+1));
  Check();
  EXPECT_EQ(Joined(editor_), "県|校");
  const std::string shown = editor_.Shown();
  LiveEditor::Committed first = Commit();
  EXPECT_EQ(first.text, "県");
  EXPECT_EQ(first.reading_chars, 2);
  reading_ = "こう";
  Check();
  EXPECT_EQ(editor_.phase(), Phase::kReviewing);
  // Nothing converts again behind the user's back while reviewing.
  provider_.words["こう"] = "高";
  EXPECT_FALSE(Refresh());
  LiveEditor::Committed second = Commit();
  EXPECT_EQ(first.text + second.text, shown);
  EXPECT_FALSE(editor_.active());
}

TEST_F(LiveEditorTest, InterimBlocksAreConvertedAlsoWhileChoosing) {
  StartWith("わたしのなまえはなかのです", 3);
  provider_.ready = false;
  ASSERT_TRUE(MoveCut(-1, false));
  EXPECT_EQ(Joined(editor_), "わた|しの|名前|は|中野|です");
  EXPECT_TRUE(editor_.blocks()[1].interim);
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "わた|しの|名前|は|中野|です");
  provider_.ready = true;
  provider_.words["なまえ"] = "名まえ";  // the others are not replaced
  EXPECT_TRUE(Refresh());
  Check();
  EXPECT_EQ(Joined(editor_), "わた|死の|名前|は|中野|です");
  // After Enter nothing is replaced.
  MoveCut(-1, false);
  provider_.ready = false;
  MoveCut(-1, false);
  Commit();
  reading_ = std::string(Util::Utf8SubString(reading_, 1));
  const std::string shown = editor_.Shown();
  provider_.ready = true;
  EXPECT_FALSE(Refresh());
  EXPECT_EQ(editor_.Shown(), shown);
}

TEST_F(LiveEditorTest, ARecentConversionFillsTheInterimRest) {
  // What was shown helps nothing here (all kana).
  reading_ = "わたしのなまえはなかのです";
  provider_.ready = false;
  editor_.Start({{reading_, reading_, Origin::kMachine}}, "", 8);
  driver_.Run(false);  // asks for the rest "なかのです"
  Check();
  // Held: the cut moves faster than conversions come; the latest waits.
  for (int i = 0; i < 4; ++i) ASSERT_TRUE(MoveCut(-1, true));
  Check();
  EXPECT_EQ(Joined(editor_), "わたしの|なまえはなかのです");
  const int asked = provider_.display_calls;
  // The one asked before is ready: where the readings end the same; the
  // rest stays in kana. The latest is asked for now.
  provider_.peek_ready = true;
  EXPECT_TRUE(Refresh());
  Check();
  EXPECT_EQ(Joined(editor_), "わたしの|なまえは|中野|です");
  EXPECT_TRUE(editor_.blocks()[2].interim);
  EXPECT_EQ(provider_.display_calls, asked + 1);
  // Its own conversion replaces it.
  provider_.peek_ready = false;
  provider_.ready = true;
  EXPECT_TRUE(Refresh());
  Check();
  EXPECT_EQ(Joined(editor_), "わたしの|名前|は|中野|です");
}

TEST_F(LiveEditorTest, TheDriverAsksForNoDisplayWhileARepeatWaits) {
  StartWith("わたしのなまえはなかのです", 13);
  provider_.ready = false;
  ASSERT_TRUE(MoveCut(-1, false));  // asked for
  const int asked = provider_.display_calls;
  for (int i = 0; i < 5; ++i) ASSERT_TRUE(MoveCut(-1, true));
  EXPECT_EQ(provider_.display_calls, asked);  // only the latest waits
  provider_.ready = true;
  Refresh();  // the one on its way comes; the latest is asked for and comes
  EXPECT_EQ(provider_.display_calls, asked + 1);
  Check();
  EXPECT_EQ(Joined(editor_), "わたしのなまえ|は|中野|です");
}

TEST_F(LiveEditorTest, MovingBetweenThePhrasesShown) {
  editor_.StartMoving(provider_.Convert("わたしのなまえ"), "", -1);
  driver_.Run(false);
  reading_ = "わたしのなまえ";
  Check();
  EXPECT_EQ(editor_.phase(), Phase::kMoving);
  EXPECT_EQ(editor_.focus(), 2);
  EXPECT_EQ(Joined(editor_), "私|の|名前");
  // What was seen does not change.
  provider_.words["なまえ"] = "名まえ";
  EXPECT_FALSE(Refresh());
  ASSERT_TRUE(MoveBlock(-1));
  ASSERT_TRUE(MoveBlock(-1));
  EXPECT_EQ(editor_.focus(), 0);
  ASSERT_TRUE(Convert(+1));
  Check();
  EXPECT_EQ(editor_.phase(), Phase::kChoosing);
  EXPECT_EQ(Joined(editor_), "わたし|の|名前");
  EXPECT_EQ(Commit().text, "わたし");
  EXPECT_EQ(Commit().text, "の名前");
}

TEST_F(LiveEditorTest, ChoosingByIndex) {
  editor_.StartMoving(provider_.Convert("わたしのなまえ"), "", -1);
  driver_.Run(false);
  reading_ = "わたしのなまえ";
  ASSERT_TRUE(MoveBlock(-1));
  ASSERT_TRUE(MoveBlock(-1));
  // Not while moving (no list).
  EXPECT_FALSE(editor_.Choose(0));
  ASSERT_TRUE(Convert(+1));
  const LiveEditor::View view = editor_.GetView();
  ASSERT_GE(view.candidates.size(), 2);
  EXPECT_TRUE(editor_.Choose(0));
  driver_.Run(false);
  Check();
  EXPECT_EQ(editor_.phase(), Phase::kChoosing);
  EXPECT_EQ(editor_.GetView().candidate, 0);
  EXPECT_EQ(editor_.blocks()[0].display, view.candidates[0]);
  // None such: nothing changes.
  EXPECT_FALSE(editor_.Choose(view.candidates.size()));
  EXPECT_EQ(editor_.GetView().candidate, 0);
}

// F6-F10: the block they are at shown as another script of its reading.
TEST_F(LiveEditorTest, ShowingTheFocusedBlockAsAnotherScript) {
  editor_.StartMoving(provider_.Convert("わたしのなまえ"), "", -1);
  driver_.Run(false);
  reading_ = "わたしのなまえ";
  ASSERT_TRUE(MoveBlock(-1));  // at "の"
  EXPECT_EQ(editor_.focus(), 1);
  ASSERT_EQ(editor_.TransliterationTarget(), std::optional<size_t>(1));
  EXPECT_TRUE(editor_.ShowTargetAs("ノ"));
  driver_.Run(false);
  Check();
  // Only that block; it stays the focused one, and is the user's.
  EXPECT_EQ(Joined(editor_), "私|ノ|名前");
  EXPECT_EQ(editor_.phase(), Phase::kMoving);
  EXPECT_EQ(editor_.focus(), 1);
  EXPECT_EQ(editor_.blocks()[1].origin, Origin::kUser);
  EXPECT_TRUE(editor_.blocks()[1].writer.empty());
  EXPECT_TRUE(editor_.blocks()[1].applied.empty());
  // What a later conversion brings does not change it (R3).
  provider_.words["の"] = "之";
  EXPECT_FALSE(Refresh());
  EXPECT_EQ(Joined(editor_), "私|ノ|名前");
  // Back to the reading (F6), then Enter commits what is shown up to it.
  EXPECT_TRUE(editor_.ShowTargetAs("の"));
  driver_.Run(false);
  EXPECT_EQ(Commit().text, "私の");
  EXPECT_EQ(Commit().text, "名前");
}

TEST_F(LiveEditorTest, ShowingTheBlockBeingCutAsAnotherScriptLeavesTheCut) {
  StartWith("わたしのなまえ", 3);
  ASSERT_EQ(editor_.phase(), Phase::kCutting);
  ASSERT_EQ(editor_.TransliterationTarget(), std::optional<size_t>(0));
  EXPECT_TRUE(editor_.ShowTargetAs("ワタシ"));
  driver_.Run(false);
  Check();  // R6: not cutting any more, so it need not be its reading
  EXPECT_EQ(editor_.phase(), Phase::kMoving);
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_EQ(Joined(editor_), "ワタシ|の|名前");
  // Moving the cut again starts from its reading (the rest converted again).
  ASSERT_TRUE(MoveCut(-1, false));
  Check();
  EXPECT_EQ(Joined(editor_), "わた|死の|名前");
  EXPECT_EQ(editor_.phase(), Phase::kCutting);
}

TEST_F(LiveEditorTest, ShowingAnotherScriptWhileChoosingDropsTheList) {
  editor_.StartMoving(provider_.Convert("わたしのなまえ"), "", -1);
  driver_.Run(false);
  reading_ = "わたしのなまえ";
  ASSERT_TRUE(MoveBlock(-1));
  ASSERT_TRUE(MoveBlock(-1));
  ASSERT_TRUE(Convert(+1));
  ASSERT_EQ(editor_.phase(), Phase::kChoosing);
  EXPECT_TRUE(editor_.ShowTargetAs("ワタシ"));
  driver_.Run(false);
  Check();
  EXPECT_EQ(editor_.phase(), Phase::kMoving);
  EXPECT_TRUE(editor_.GetView().candidates.empty());
  EXPECT_EQ(Joined(editor_), "ワタシ|の|名前");
}

TEST_F(LiveEditorTest, NoTargetForTheEmptyBlockBeforeTheCut) {
  StartWith("わたしのなまえ", 3);
  ASSERT_TRUE(CutToStart());  // the block before the cut is empty
  EXPECT_EQ(editor_.TransliterationTarget(), std::nullopt);
  EXPECT_FALSE(editor_.ShowTargetAs("x"));
  Check();
  EXPECT_EQ(editor_.phase(), Phase::kCutting);
}

TEST_F(LiveEditorTest, ShowingAnEmptyTextChangesNothing) {
  StartWith("わたしのなまえ", 3);
  const std::string before = Joined(editor_);
  EXPECT_FALSE(editor_.ShowTargetAs(""));
  EXPECT_EQ(Joined(editor_), before);
  EXPECT_EQ(editor_.phase(), Phase::kCutting);
}

TEST_F(LiveEditorTest, ChoosingStartsFromWhatIsShownEvenIfNotFound) {
  editor_.StartMoving(provider_.Convert("わたしのなまえ"), "", -1);
  driver_.Run(false);
  reading_ = "わたしのなまえ";
  ASSERT_TRUE(MoveBlock(-1));
  ASSERT_TRUE(MoveBlock(-1));
  EXPECT_EQ(editor_.focus(), 0);
  // The conversion now finds another first candidate than the one shown.
  provider_.words["わたし"] = "渡し";
  ASSERT_TRUE(Convert(+1));
  Check();
  // Shown first, inserted (私 渡し わたし わたし*): the next is 渡し...
  EXPECT_EQ(Joined(editor_), "渡し|の|名前");
  ASSERT_TRUE(Convert(+1));
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "わたし*|の|名前");
  // ... and the cycle comes back to what was shown.
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "私|の|名前");
}

TEST_F(LiveEditorTest, TheShownDisplayFillsTheRestWhileTheCutMoves) {
  StartWith("わたしのなまえはなかのです", 12);
  provider_.ready = false;  // conversions never come in time
  for (int i = 0; i < 8; ++i) ASSERT_TRUE(MoveCut(-1, true));
  Check();
  // What was shown, where the reading ends the same (the cut splits only
  // the phrase it is in).
  EXPECT_EQ(Joined(editor_), "わたしの|名前|は|中野|です");
  ASSERT_TRUE(MoveCut(-1, true));
  EXPECT_EQ(Joined(editor_), "わたし|の|名前|は|中野|です");
}

TEST_F(LiveEditorTest, EditsAtTheCut) {
  StartWith("わたしのなまえ", 3);
  // Backspace: before the cut.
  ASSERT_TRUE(Edit("わたのなまえ"));
  EXPECT_EQ(Joined(editor_), "わた|の|名前");
  // Typing: at the cut (romaji pending in the block).
  ASSERT_TRUE(Edit("わたｋのなまえ"));
  EXPECT_EQ(Joined(editor_), "わたｋ|の|名前");
  ASSERT_TRUE(Edit("わたくのなまえ"));
  EXPECT_EQ(Joined(editor_), "わたく|の|名前");
  // Delete: after the cut.
  ASSERT_TRUE(Edit("わたくなまえ"));
  EXPECT_EQ(Joined(editor_), "わたく|名前");
  // Deleting all before the cut leaves it at the start; Backspace there
  // deletes nothing (a held one does not go on from the other end).
  ASSERT_TRUE(Edit("わたなまえ"));
  ASSERT_TRUE(Edit("わなまえ"));
  ASSERT_TRUE(Edit("なまえ"));
  EXPECT_EQ(editor_.CutPosition(), 0);
  EXPECT_EQ(editor_.phase(), Phase::kCutting);
  ASSERT_TRUE(Edit("なまえ"));  // the composer deleted nothing
  EXPECT_EQ(editor_.Reading(), "なまえ");
}

TEST_F(LiveEditorTest, LeavingTheCutFixesTheBlock) {
  StartWith("わたしのなまえはなかのです", 3);
  ASSERT_TRUE(MoveBlock(+1));
  Check();
  EXPECT_EQ(editor_.phase(), Phase::kMoving);
  EXPECT_EQ(editor_.focus(), 1);
  EXPECT_EQ(editor_.blocks()[0].origin, Origin::kUser);
  EXPECT_EQ(Joined(editor_), "私|の|名前|は|中野|です");
}

// Spans as "reading:display" (interim: "~" after it), "|" between them.
std::string SpansText(const std::vector<Span>& spans) {
  std::string out;
  for (const Span& span : spans) {
    if (!out.empty()) out += "|";
    out += span.reading + ":" + span.display + (span.interim ? "~" : "");
  }
  return out;
}

// What was shown before any change (zenz_learning.md §2: S0) stays the
// sentence the editor started with, whatever the blocks; each commit hands
// it over with where the blocks start in it.
TEST_F(LiveEditorTest, TheOriginalIsWhatWasShownBeforeAnyChange) {
  std::vector<Span> shown = provider_.Convert("けんこうです");
  for (Span& span : shown) {
    span.writer.assign(Util::CharsLen(span.display), Writer::kModel);
  }
  editor_.Start(shown, "", 2);
  driver_.Run(false);
  reading_ = "けんこうです";
  Check();
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "県|校|です");
  EXPECT_EQ(SpansText(editor_.Original()), "けんこう:健康|です:です");
  EXPECT_EQ(editor_.Original()[0].writer,
            std::vector<Writer>(2, Writer::kModel));

  const LiveEditor::Committed first = Commit();
  EXPECT_EQ(first.text, "県");
  EXPECT_EQ(SpansText(first.blocks), "けん:県");
  EXPECT_EQ(first.blocks[0].origin, Origin::kUser);
  EXPECT_EQ(first.following, "こう");
  EXPECT_EQ(SpansText(first.original), "けんこう:健康|です:です");
  EXPECT_EQ(first.original_offset, 0);
  reading_ = "こうです";
  const LiveEditor::Committed second = Commit();
  EXPECT_EQ(SpansText(second.blocks), "こう:校|です:です");
  EXPECT_EQ(second.following, "");
  EXPECT_EQ(SpansText(second.original), "けんこう:健康|です:です");
  EXPECT_EQ(second.original_offset, 2);
}

// A cut through a candidate the user chose (Space): what is after the cut
// is fixed, shown as the reading's kana inside a kanji run, and kept as
// chosen where the cut falls between phrases (live_editor.md §9).
TEST_F(LiveEditorTest, ACutThroughAChosenCandidateKeepsItsRestFixed) {
  const std::vector<Span> shown = {
      {"わたし", "私", Origin::kUser},
      {"の", "の", Origin::kUser},
      {"なまえ", "名前", Origin::kUser}};
  editor_.Start(shown, "", 6);  // one character before the end
  EXPECT_EQ(SpansText(editor_.blocks()), "わたしのなま:わたしのなま|え:え");
  EXPECT_EQ(editor_.blocks().back().origin, Origin::kUser);
  editor_.Start(shown, "", 4);  // between the phrases: the chosen text stays
  EXPECT_EQ(SpansText(editor_.blocks()), "わたしの:わたしの|なまえ:名前");
}

// The key enters the blocks of the candidate chosen (Space): Right the
// first, Left the last, the others keep the candidate's text; a candidate of
// one phrase is one block, all of it.
TEST_F(LiveEditorTest, EnteringTheBlocksOfAChosenCandidate) {
  const std::vector<Span> chosen = {{"わたし", "私", Origin::kUser},
                                    {"の", "の", Origin::kUser},
                                    {"なまえ", "名前", Origin::kUser}};
  editor_.StartMoving(chosen, "", +1);
  EXPECT_EQ(editor_.phase(), Phase::kMoving);
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_EQ(SpansText(editor_.blocks()), "わたし:私|の:の|なまえ:名前");
  editor_.StartMoving(chosen, "", -1);
  EXPECT_EQ(editor_.focus(), 2);
  EXPECT_EQ(SpansText(editor_.blocks()), "わたし:私|の:の|なまえ:名前");

  editor_.StartMoving({{"おはよう", "お早う", Origin::kUser}}, "", +1);
  EXPECT_EQ(editor_.blocks().size(), 1);
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_EQ(editor_.blocks()[0].reading, "おはよう");
  editor_.StartMoving({{"おはよう", "お早う", Origin::kUser}}, "", -1);
  EXPECT_EQ(editor_.focus(), 0);
}

TEST_F(LiveEditorTest, TheOriginalCanBeAnEarlierDisplay) {
  // A candidate chosen with Space before the editor started: what was shown
  // before that.
  editor_.Start(provider_.Convert("けんこう"), "", 2,
                {{"けんこう", "健康", Origin::kMachine}});
  driver_.Run(false);
  EXPECT_EQ(SpansText(editor_.Original()), "けんこう:健康");
  // Not of the same reading: what is shown.
  editor_.StartMoving(provider_.Convert("けんこう"), "", +1,
                      {{"けん", "県", Origin::kMachine}});
  EXPECT_EQ(SpansText(editor_.Original()), "けんこう:健康");
}

TEST_F(LiveEditorTest, AnEditedReadingIsInTheOriginalOnceDisplayed) {
  StartWith("なまえ", 3);
  EXPECT_EQ(SpansText(editor_.Original()), "なまえ:名前");
  // Typed at the cut: the reading, not shown before.
  ASSERT_TRUE(Edit("なまえは"));
  EXPECT_EQ(SpansText(editor_.Original()), "なまえ:名前|は:は~");
  // The cut moved before it: the display of the rest shows it.
  ASSERT_TRUE(MoveCut(-1, false));
  Check();
  EXPECT_EQ(SpansText(editor_.Original()), "なまえ:名前|は:は");
  // Deleted inside a span: the span is its reading now.
  ASSERT_TRUE(MoveCut(-1, false));
  ASSERT_TRUE(MoveCut(-1, false));
  ASSERT_TRUE(Edit("なえは"));
  EXPECT_EQ(SpansText(editor_.Original()), "なえ:なえ~|は:は");
}

// Enter as a conventional input method's (enter_commits_to_block off): all
// that is shown at once, wherever the cut or the focus is.
TEST_F(LiveEditorTest, EnterOnceCommitsAllThatIsShown) {
  StartWith("けんこうです", 2);
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "県|校|です");
  const std::string shown = editor_.Shown();
  const LiveEditor::Committed committed = CommitAll();
  EXPECT_EQ(committed.text, shown);
  EXPECT_EQ(committed.reading_chars, 6);
  EXPECT_EQ(SpansText(committed.blocks), "けん:県|こう:校|です:です");
  EXPECT_EQ(committed.blocks[0].origin, Origin::kUser);
  EXPECT_EQ(committed.following, "");
  EXPECT_EQ(committed.original_offset, 0);
  EXPECT_FALSE(editor_.active());
  EXPECT_EQ(editor_.phase(), Phase::kNone);

  // At the first block while moving; the block being cut, in its reading;
  // the cut before the first character.
  editor_.StartMoving(provider_.Convert("わたしのなまえ"), "", +1);
  driver_.Run(false);
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_EQ(CommitAll().text, "私の名前");
  EXPECT_FALSE(editor_.active());
  StartWith("わたしのなまえ", 3);
  EXPECT_EQ(CommitAll().text, "わたしの名前");
  EXPECT_FALSE(editor_.active());
  StartWith("わたしのなまえ", 0);
  EXPECT_EQ(CommitAll().text, "私の名前");
  EXPECT_FALSE(editor_.active());
  // Nothing when not active.
  EXPECT_EQ(CommitAll().text, "");
}

// Random keys: after each, the rules hold, a non-editing operation changes
// nothing but what a refresh may, and committing all gives what is shown.
// What the composer had (typed なかのです after a voice result わたしの /
// ナマエは, its second block a user dictionary word on 名前は).
std::vector<Span> WithVoice(FakeProvider& provider) {
  std::vector<Span> shown = {Voice("わたしの", "わたしの"),
                             Voice("なまえは", "ナマエは", "名前は")};
  for (Span& span : provider.Convert("なかのです")) {
    shown.push_back(std::move(span));
  }
  return shown;
}

// Voice blocks are shown as recognized: the display of the rest converts
// around them (Request.fixed), and what comes back for them is not used,
// whatever the provider writes there (V6).
TEST_F(LiveEditorTest, VoiceBlocksStayAsRecognized) {
  for (const bool keep_fixed : {true, false}) {
    SCOPED_TRACE(keep_fixed);
    provider_.keep_fixed = keep_fixed;
    editor_.Start(WithVoice(provider_), "", 2);
    driver_.Run(false);
    reading_ = "わたしのなまえはなかのです";
    Check();
    // The cut inside the first block: it is the user's now; the rest of it
    // is converted, the second block is not.
    EXPECT_EQ(Joined(editor_), "わた|死の|ナマエは|中野|です");
    EXPECT_EQ(provider_.last_fixed,
              std::vector<FixedSpan>({{2, "なまえは", "ナマエは"}}));
    EXPECT_EQ(editor_.blocks()[2].origin, Origin::kWord);
    // The cut at the end of the first: the second as it was.
    ASSERT_TRUE(MoveCut(+1, false));
    ASSERT_TRUE(MoveCut(+1, false));
    Check();
    EXPECT_EQ(Joined(editor_), "わたしの|ナマエは|中野|です");
    ASSERT_TRUE(MoveCut(+1, false));
    EXPECT_EQ(Joined(editor_), "わたしのな|まえは|中野|です");
    EXPECT_TRUE(provider_.last_fixed.empty());
    editor_.Cancel();
  }
}

// One Space on a voice block gives the text as recognized (§5 ⑤); the
// candidates: what is shown, the text as recognized, the user dictionary's
// words of the reading (a word block), then the others.
TEST_F(LiveEditorTest, OneSpaceGoesBackToWhatWasRecognized) {
  provider_.user_words["なまえは"] = "なまえ派";
  editor_.StartMoving(WithVoice(provider_), "", +1);
  driver_.Run(false);
  reading_ = "わたしのなまえはなかのです";
  ASSERT_TRUE(MoveBlock(+1));
  ASSERT_TRUE(Convert(+1));
  Check();
  EXPECT_EQ(Joined(editor_), "わたしの|名前は|中野|です");
  EXPECT_EQ(editor_.GetView().candidates,
            std::vector<std::string>(
                {"ナマエは", "名前は", "なまえ派", "なまえは", "なまえは*"}));
  // Another candidate; moving away and back, the text as recognized is
  // still the second.
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "わたしの|なまえ派|中野|です");
  ASSERT_TRUE(MoveBlock(+1));
  ASSERT_TRUE(MoveBlock(-1));
  EXPECT_EQ(editor_.blocks()[1].origin, Origin::kUser);
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "わたしの|名前は|中野|です");
  // A block as recognized (no word): its words are not put first.
  ASSERT_TRUE(MoveBlock(-1));
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(editor_.GetView().candidates,
            std::vector<std::string>({"わたしの", "私の", "わたしの*"}));
}

// A block made by the cut over a voice block and typed text: shown as it
// was first when Space is pressed, or when the cut is left (§5 ⑥).
TEST_F(LiveEditorTest, ABlockOverVoiceKeepsWhatWasShown) {
  editor_.Start(WithVoice(provider_), "", 13);
  driver_.Run(false);
  reading_ = "わたしのなまえはなかのです";
  ASSERT_TRUE(Convert(+1));
  Check();
  EXPECT_EQ(Joined(editor_), "わたしのナマエは中野です");
  EXPECT_EQ(editor_.GetView().candidates.front(), "わたしのナマエは中野です");
  // Leaving the cut over the two voice blocks.
  editor_.Cancel();
  editor_.Start(WithVoice(provider_), "", 8);
  driver_.Run(false);
  ASSERT_TRUE(MoveBlock(+1));
  Check();
  EXPECT_EQ(Joined(editor_), "わたしのナマエは|中野|です");
  EXPECT_EQ(editor_.blocks()[0].origin, Origin::kUser);
}

TEST_F(LiveEditorTest, RandomOperationsKeepTheRules) {
  RunRandomOperations(/*to_block=*/true);
}

// The same with Enter committing all (enter_commits_to_block off): one
// Enter commits exactly what is shown and ends the editor.
TEST_F(LiveEditorTest, RandomOperationsKeepTheRulesCommittingAll) {
  RunRandomOperations(/*to_block=*/false);
}

void LiveEditorTest::RunRandomOperations(const bool to_block) {
  std::mt19937 random(20261129);
  const std::vector<std::string> readings = {
      "わたしのなまえはなかのです", "けんこう", "なまえ"};
  // Voice blocks (voice_segments.md §9 5): the ones there are, as they
  // were (V5, V6); only the user's operations on them change them.
  const std::vector<Span> voice = {WithVoice(provider_)[0],
                                   WithVoice(provider_)[1]};
  auto voice_kept = [&] {
    for (const Span& block : editor_.blocks()) {
      if (!IsVoice(block)) continue;
      EXPECT_TRUE(std::any_of(voice.begin(), voice.end(), [&](const Span& v) {
        return v.reading == block.reading && v.display == block.display &&
               v.origin == block.origin && v.asr == block.asr;
      })) << block.reading << " " << block.display;
    }
  };
  auto voice_blocks = [&] {
    std::vector<std::string> out;
    size_t pos = 0;
    for (const Span& block : editor_.blocks()) {
      if (IsVoice(block)) out.push_back(absl::StrCat(pos, block.display));
      pos += Util::CharsLen(block.reading);
    }
    return out;
  };
  for (int round = 0; round < 600; ++round) {
    editor_.Cancel();
    const std::string reading = readings[round % readings.size()];
    const size_t length = Util::CharsLen(reading);
    if (round % 5 == 4) {
      // From a candidate the user chose (Space, Tab): its phrases are fixed
      // (kUser); the key enters its blocks (first or last focused) or the
      // cut goes through one of them (live_editor.md §9).
      std::vector<Span> chosen = provider_.Convert(reading);
      for (Span& span : chosen) span.origin = Origin::kUser;
      if (random() % 2 == 0) {
        editor_.StartMoving(chosen, "", random() % 2 ? +1 : -1);
        EXPECT_EQ(editor_.phase(), Phase::kMoving);
      } else {
        editor_.Start(chosen, "", random() % (length + 1));
      }
      driver_.Run(false);
      reading_ = reading;
      Check();
    } else if (round % 2 == 1) {
      // After a voice result.
      provider_.keep_fixed = random() % 2 == 0;
      editor_.Start(WithVoice(provider_), "",
                    random() % (Util::CharsLen(readings[0]) + 1));
      driver_.Run(false);
      reading_ = readings[0];
      Check();
    } else {
      StartWith(reading, random() % (length + 1));
    }
    for (int step = 0; step < 40 && editor_.active(); ++step) {
      voice_kept();
      provider_.ready = random() % 2 == 0;
      const std::string before = editor_.Shown();
      const Phase phase = editor_.phase();
      switch (random() % 8) {
        case 0:
          MoveCut(random() % 2 ? 1 : -1, random() % 4 == 0);
          break;
        case 1:
          MoveBlock(random() % 2 ? 1 : -1, random() % 4 == 0);
          break;
        case 2:
          Convert(random() % 2 ? 1 : -1);
          break;
        case 3: {
          // Refresh: only the machine's blocks after the focus may change;
          // while choosing only interim ones, after Enter none. The voice
          // blocks stay (V6).
          const std::vector<Span> blocks = editor_.blocks();
          const std::vector<std::string> voice_before = voice_blocks();
          Refresh();
          EXPECT_EQ(voice_blocks(), voice_before);
          if (phase == Phase::kReviewing) {
            EXPECT_EQ(editor_.Shown(), before);
          }
          if (phase == Phase::kChoosing || phase == Phase::kMoving) {
            std::string kept, now;
            for (size_t i = 0; i <= editor_.focus(); ++i) {
              kept += blocks[i].display;
              now += editor_.blocks()[i].display;
            }
            EXPECT_EQ(now, kept);
            // The blocks not interim stay, in order.
            std::vector<std::string> fixed_before, fixed_after;
            for (const Span& b : blocks) {
              if (!b.interim) fixed_before.push_back(b.reading + b.display);
            }
            for (const Span& b : editor_.blocks()) {
              if (!b.interim) fixed_after.push_back(b.reading + b.display);
            }
            size_t j = 0;
            for (const std::string& b : fixed_after) {
              if (j < fixed_before.size() && b == fixed_before[j]) ++j;
            }
            EXPECT_EQ(j, fixed_before.size());
          }
          break;
        }
        case 4: {
          // Commit: a leading part of what is shown; committing all: all
          // of it, and the editor ends.
          const LiveEditor::Committed c = to_block ? Commit() : CommitAll();
          EXPECT_EQ(before.substr(0, c.text.size()), c.text);
          if (!to_block) {
            EXPECT_EQ(c.text, before);
            EXPECT_FALSE(editor_.active());
          }
          reading_ = std::string(
              Util::Utf8SubString(reading_, c.reading_chars));
          break;
        }
        case 5: {
          // Typing at the cut.
          if (editor_.phase() == Phase::kReviewing) break;
          const size_t at = editor_.CutPosition();
          Edit(std::string(Util::Utf8SubString(reading_, 0, at)) + "あ" +
               std::string(Util::Utf8SubString(reading_, at)));
          break;
        }
        case 6: {
          // Backspace at the cut.
          if (editor_.phase() == Phase::kReviewing) break;
          const size_t at = editor_.CutPosition();
          if (at == 0) break;
          Edit(std::string(Util::Utf8SubString(reading_, 0, at - 1)) +
               std::string(Util::Utf8SubString(reading_, at)));
          break;
        }
        case 7:
          if (random() % 2) {
            CutToStart();
          } else {
            CutToEnd();
          }
          break;
      }
      Check();
      if (!editor_.active()) break;
    }
    if (editor_.active()) {
      // Committing until done gives exactly what is shown.
      const std::string shown = editor_.Shown();
      std::string committed;
      for (int i = 0; i < 100 && editor_.active(); ++i) {
        committed += to_block ? Commit().text : CommitAll().text;
        // Committing all: done at once.
        if (!to_block) EXPECT_FALSE(editor_.active());
      }
      EXPECT_EQ(committed, shown);
    }
  }
}

}  // namespace
}  // namespace live
}  // namespace mozc
