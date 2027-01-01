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
  std::string Quick(const std::string& left,
                    const std::string& reading) override {
    std::string out;
    for (const Span& span : Convert(reading)) out += span.display;
    return out;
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

// Spans as "reading:display" (interim: "~" after it), "|" between them.
std::string SpansText(const std::vector<Span>& spans) {
  std::string out;
  for (const Span& span : spans) {
    if (!out.empty()) out += "|";
    out += span.reading + ":" + span.display + (span.interim ? "~" : "");
  }
  return out;
}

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

constexpr char kSentence[] = "わたしのなまえはなかのです";

class LiveEditorTest : public ::testing::Test {
 protected:
  // Starts with the conversion of `reading` shown.
  void StartWith(const std::string& reading) {
    StartShown(provider_.Convert(reading), reading);
  }
  void StartShown(std::vector<Span> shown, const std::string& reading) {
    driver_.Reset();
    editor_.Start(std::move(shown), "");
    reading_ = reading;
    Check();
  }
  void Check() { EXPECT_EQ(editor_.CheckInvariants(reading_), ""); }
  bool Done(const bool done, const bool repeat = false) {
    driver_.Run(repeat);
    Check();
    return done;
  }
  bool Move(int direction, bool repeat = false) {
    return Done(editor_.MoveFocus(direction, repeat), repeat);
  }
  bool Resize(int direction, bool repeat = false) {
    return Done(editor_.Resize(direction, repeat), repeat);
  }
  bool Convert(int direction) { return Done(editor_.Convert(direction)); }
  bool Return() { return Done(editor_.Return()); }
  // Typed at the caret, as the composer does.
  bool Type(const std::string& text, size_t pending = 0) {
    if (editor_.state() == State::kSelecting) editor_.ComposeAtEnd();
    const size_t at = editor_.CaretPosition();
    reading_ = std::string(Util::Utf8SubString(reading_, 0, at)) + text +
               std::string(Util::Utf8SubString(reading_, at));
    return Done(
        editor_.SetReading(reading_, at + Util::CharsLen(text), pending));
  }
  // The character before (or after) the caret deleted.
  bool Delete(bool before) {
    const size_t at = editor_.CaretPosition();
    if (before ? at == 0 : at >= Util::CharsLen(reading_)) return true;
    const size_t from = before ? at - 1 : at;
    reading_ = std::string(Util::Utf8SubString(reading_, 0, from)) +
               std::string(Util::Utf8SubString(reading_, from + 1));
    return Done(editor_.SetReading(reading_, from));
  }
  LiveEditor::Committed Committing(LiveEditor::Committed committed) {
    reading_ =
        std::string(Util::Utf8SubString(reading_, committed.reading_chars));
    driver_.Run(false);
    Check();
    return committed;
  }
  LiveEditor::Committed Commit() { return Committing(editor_.Commit()); }
  LiveEditor::Committed CommitAll() { return Committing(editor_.CommitAll()); }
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

// Selecting.

TEST_F(LiveEditorTest, SelectingThePhrasesAsTheyWereSeen) {
  StartWith(kSentence);
  provider_.words["なまえ"] = "名まえ";  // nothing is converted again
  ASSERT_TRUE(Move(+1));
  EXPECT_EQ(editor_.state(), State::kSelecting);
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_EQ(Joined(editor_), "私|の|名前|は|中野|です");
  EXPECT_EQ(editor_.GetView().cursor, 1);
  ASSERT_TRUE(Return());
  ASSERT_TRUE(Move(-1));
  EXPECT_EQ(editor_.focus(), 5);
  EXPECT_FALSE(Refresh());
  EXPECT_EQ(Joined(editor_), "私|の|名前|は|中野|です");
  // Passing over a block fixes nothing.
  ASSERT_TRUE(Move(-1));
  EXPECT_FALSE(editor_.HasFixed());
}

TEST_F(LiveEditorTest, SelectingWrapsOnAFreshPressStopsOnRepeat) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  EXPECT_TRUE(Move(-1, /*repeat=*/true));
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_TRUE(Move(-1));
  EXPECT_EQ(editor_.focus(), 2);
  EXPECT_TRUE(Move(+1, /*repeat=*/true));
  EXPECT_EQ(editor_.focus(), 2);
  EXPECT_TRUE(Move(+1));
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_TRUE(Done(editor_.FocusLast()));
  EXPECT_EQ(editor_.focus(), 2);
  EXPECT_TRUE(Done(editor_.FocusFirst()));
  EXPECT_EQ(editor_.focus(), 0);
  // A single block stays.
  StartWith("なまえ");
  EXPECT_TRUE(Move(+1));
  EXPECT_TRUE(Move(+1));
  EXPECT_TRUE(Move(-1));
  EXPECT_EQ(editor_.focus(), 0);
}

// Resizing.

TEST_F(LiveEditorTest, ResizingFromTheEndTakesAllOfTheText) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(editor_.state(), State::kSelecting);
  EXPECT_EQ(Joined(editor_), "私のなま|え");
  ASSERT_TRUE(Resize(-1));
  ASSERT_TRUE(Resize(-1));
  // Between the phrases, all as it was shown.
  EXPECT_EQ(Joined(editor_), "私の|名前");
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(Joined(editor_), "私|の|名前");
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Resize(+1));
  EXPECT_EQ(editor_.blocks()[0].reading, "わ");
  EXPECT_EQ(editor_.blocks()[0].origin, Origin::kUser);
  // One character: it, either way.
  for (const int direction : {-1, +1}) {
    StartWith("の");
    ASSERT_TRUE(Resize(direction));
    EXPECT_EQ(SpansText(editor_.blocks()), "の:の");
  }
}

TEST_F(LiveEditorTest, ResizingIsNeverToNothing) {
  StartWith("けんこう");
  ASSERT_TRUE(Resize(+1));
  EXPECT_TRUE(Resize(-1, /*repeat=*/true));
  EXPECT_EQ(editor_.blocks()[0].reading, "け");
  EXPECT_TRUE(Resize(-1));  // wraps to the end
  EXPECT_EQ(Joined(editor_), "健康");
  EXPECT_TRUE(Resize(+1, /*repeat=*/true));
  EXPECT_EQ(Joined(editor_), "健康");
  EXPECT_TRUE(Resize(+1));  // and back to one character
  EXPECT_EQ(editor_.blocks()[0].reading, "け");
}

TEST_F(LiveEditorTest, ResizedBlocksAreShownConvertedWhileWaiting) {
  StartWith(kSentence);
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Move(+1));  // 名前
  provider_.ready = false;
  ASSERT_TRUE(Resize(+1));
  // The phrases shown, as one; what is after it as it was.
  EXPECT_EQ(Joined(editor_), "私|の|名前は|中野|です");
  ASSERT_TRUE(Resize(+1));
  // Mozc's conversion for now, not the reading.
  EXPECT_EQ(Joined(editor_), "私|の|名前はな|かの|です");
  EXPECT_TRUE(editor_.blocks()[2].interim);
  provider_.words["なまえはな"] = "名前花";
  provider_.ready = true;
  EXPECT_TRUE(Refresh());
  Check();
  EXPECT_EQ(Joined(editor_), "私|の|名前花|かのです");
  EXPECT_FALSE(editor_.blocks()[2].interim);
  EXPECT_EQ(editor_.blocks()[2].origin, Origin::kUser);
}

// While the keys go on, the block resized and the one after it are shown as
// their readings (where the cut is in the reading); the rest as converted.
TEST_F(LiveEditorTest, ResizingShowsTheBlockAndTheNextInKana) {
  StartWith(kSentence);
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Move(+1));  // 名前
  ASSERT_TRUE(Resize(+1));
  ASSERT_TRUE(Resize(+1));
  auto texts = [&](const bool kana) {
    std::string out;
    for (const auto& segment : editor_.GetView(kana).segments) {
      if (!out.empty()) out += "|";
      out += segment.text;
    }
    return out;
  };
  EXPECT_EQ(texts(/*kana=*/false), "私|の|名前はな|かのです");
  EXPECT_EQ(texts(/*kana=*/true), "私|の|なまえはな|かのです");
  // The caret at the right edge of the block, in what is shown.
  EXPECT_EQ(editor_.GetView(/*resize_kana=*/true).cursor, 7);
  // A shorter block: the one after it gets what it gave back.
  ASSERT_TRUE(Resize(-1));
  ASSERT_TRUE(Resize(-1));
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(texts(/*kana=*/true), "私|の|なま|えは|中野|です");
  // The last block: nothing after it.
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(texts(/*kana=*/true), "わたしのなま|え");
  // With the menu open, the candidates are shown as they are.
  ASSERT_TRUE(editor_.Convert(+1));
  EXPECT_EQ(texts(/*kana=*/true), texts(/*kana=*/false));
}

TEST_F(LiveEditorTest, AnUnsureConversionKeepsTheQuickOne) {
  StartWith("けんこう");
  provider_.ready = false;
  ASSERT_TRUE(Resize(-1));
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(editor_.blocks()[0].display, "県");
  // The model leaves it as its reading.
  provider_.words.erase("けん");
  provider_.ready = true;
  Refresh();
  Check();
  EXPECT_EQ(editor_.blocks()[0].display, "県");
  EXPECT_FALSE(editor_.blocks()[0].interim);
}

TEST_F(LiveEditorTest, ResizingWithFixedBlocks) {
  StartWith(kSentence);
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));  // わたし
  ASSERT_TRUE(Type("の"));
  // Left: what is after the last fixed one.
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(editor_.focus(), 1);
  EXPECT_EQ(editor_.blocks()[0].display,
            provider_.Candidates("", "わたし", false)[1]);
  EXPECT_EQ(editor_.blocks()[1].reading, "のなまえはなかのです");
  EXPECT_EQ(editor_.blocks().back().reading, "の");
  // Right: the first character.
  ASSERT_TRUE(Return());
  ASSERT_TRUE(Resize(+1));
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_EQ(editor_.blocks()[0].reading, "わ");
  // All of it, from a candidate chosen for all.
  std::vector<Span> chosen = provider_.Convert("わたしのなまえ");
  for (Span& span : chosen) span.origin = Origin::kUser;
  StartShown(chosen, "わたしのなまえ");
  ASSERT_TRUE(Done(editor_.Resize(-1, false, /*whole=*/true)));
  EXPECT_EQ(editor_.blocks()[0].reading, "わたしのなま");
}

TEST_F(LiveEditorTest, TheLatestWaitsWhileAKeyIsHeld) {
  StartWith(kSentence);
  provider_.ready = false;
  ASSERT_TRUE(Resize(-1));  // asked for
  const int asked = provider_.display_calls;
  for (int i = 0; i < 5; ++i) ASSERT_TRUE(Resize(-1, /*repeat=*/true));
  EXPECT_EQ(provider_.display_calls, asked);
  provider_.ready = true;
  for (int i = 0; i < 4; ++i) Refresh();
  Check();
  EXPECT_EQ(Joined(editor_), "私の名前|は|中野|です");
}

// The menu.

TEST_F(LiveEditorTest, ChoosingACandidate) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  EXPECT_FALSE(editor_.Choose(0));  // no menu
  provider_.words["わたし"] = "渡し";
  ASSERT_TRUE(Convert(+1));
  EXPECT_TRUE(editor_.menu_open());
  // What was shown is the first, even if not found again; from there on.
  EXPECT_EQ(editor_.GetView().candidates,
            std::vector<std::string>({"私", "渡し", "わたし", "わたし*"}));
  EXPECT_EQ(Joined(editor_), "渡し|の|名前");
  ASSERT_TRUE(Convert(-1));
  EXPECT_EQ(Joined(editor_), "私|の|名前");
  ASSERT_TRUE(Convert(-1));
  EXPECT_EQ(Joined(editor_), "わたし*|の|名前");
  EXPECT_TRUE(Done(editor_.Choose(2)));
  EXPECT_EQ(Joined(editor_), "わたし|の|名前");
  EXPECT_FALSE(editor_.Choose(4));
  // Moving on keeps it.
  ASSERT_TRUE(Move(+1));
  EXPECT_FALSE(editor_.menu_open());
  EXPECT_EQ(Joined(editor_), "わたし|の|名前");
  EXPECT_TRUE(editor_.HasFixed());
}

TEST_F(LiveEditorTest, ReturnGivesUpOnlyTheTentativeCandidate) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  ASSERT_TRUE(Move(-1));
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "わたし|の|なまえ");
  ASSERT_TRUE(Return());
  EXPECT_EQ(editor_.state(), State::kComposing);
  EXPECT_EQ(Joined(editor_), "わたし|の|名前");
  EXPECT_EQ(editor_.GetView().cursor, 6);
  EXPECT_TRUE(editor_.NeededForComposing());
  for (const auto& segment : editor_.GetView().segments) {
    EXPECT_FALSE(segment.highlighted);
  }
  EXPECT_FALSE(Refresh());
}

TEST_F(LiveEditorTest, ResizingClosesTheMenu) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  ASSERT_TRUE(Resize(+1));
  EXPECT_FALSE(editor_.menu_open());
  EXPECT_EQ(Joined(editor_), "私の|名前");
}

// A writing is listed once in a block's menu (candidate_lists.md §8, L3):
// one with U+FE0E looks the same as the one without.
TEST_F(LiveEditorTest, TheMenuListsAWritingOnce) {
  provider_.user_words["なまえ"] = "名前\xEF\xB8\x8E";
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(-1));
  ASSERT_TRUE(Convert(+1));
  const std::vector<std::string> menu = editor_.GetView().candidates;
  EXPECT_EQ(std::count_if(menu.begin(), menu.end(),
                          [](const std::string& c) {
                            return c == "名前" || c == "名前\xEF\xB8\x8E";
                          }),
            1);
  EXPECT_EQ(menu.front(), "名前");
}

TEST_F(LiveEditorTest, SpaceAtTheEndConvertsWhatIsAfterTheFixedBlocks) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  ASSERT_TRUE(Return());
  EXPECT_EQ(Joined(editor_), "私|の|名前");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Return());
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "わたし|のなまえ");
  EXPECT_EQ(editor_.GetView().candidates.front(), "の名前");
  // Given up: the phrases again.
  ASSERT_TRUE(Return());
  EXPECT_EQ(Joined(editor_), "わたし|の|名前");
}

// Composing with what was fixed.

TEST_F(LiveEditorTest, TypingGoesToTheEndAndKeepsWhatWasFixed) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Type("は"));
  EXPECT_EQ(editor_.state(), State::kComposing);
  EXPECT_FALSE(editor_.caret_inside());
  EXPECT_EQ(Joined(editor_), "わたし|の|名前|は");
  ASSERT_TRUE(Type("なかの"));
  EXPECT_EQ(Joined(editor_), "わたし|の|名前|は|中野");
  // Deleting at the end: the fixed ones stay until the text of them goes.
  for (int i = 0; i < 8; ++i) ASSERT_TRUE(Delete(/*before=*/true));
  EXPECT_EQ(Joined(editor_), "わたし");
  ASSERT_TRUE(Delete(/*before=*/true));
  EXPECT_FALSE(editor_.HasFixed());
  EXPECT_FALSE(editor_.NeededForComposing());
}

TEST_F(LiveEditorTest, ThePendingRomajiIsNotConverted) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  ASSERT_TRUE(Return());
  ASSERT_TRUE(Type("ｈ", /*pending=*/1));
  EXPECT_EQ(editor_.blocks().back().reading, "ｈ");
  reading_ = "わたしのなまえは";
  ASSERT_TRUE(Done(editor_.SetReading(reading_, 8)));
  EXPECT_EQ(editor_.blocks().back().reading, "は");
}

TEST_F(LiveEditorTest, TextTypedOnIsFilledByAnEarlierConversion) {
  StartWith("わたし");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  ASSERT_TRUE(Return());
  provider_.ready = false;
  ASSERT_TRUE(Type("のなまえ"));
  ASSERT_TRUE(Type("は"));
  EXPECT_EQ(editor_.Shown(), "私のなまえは");
  provider_.peek_ready = true;
  EXPECT_TRUE(Refresh());
  Check();
  EXPECT_EQ(editor_.Shown(), "私の名前は");
}

// The caret inside.

TEST_F(LiveEditorTest, CorrectingATypoInside) {
  provider_.words = {{"きょう", "今日"},   {"かい", "会"},
                     {"さ", "査"},         {"かいしゃ", "会社"},
                     {"はたらく", "働く"}, {"で", "で"}};
  StartShown({{"きょう", "今日", Origin::kMachine},
              {"かいさで", "会査で", Origin::kMachine},
              {"はたらく", "働く", Origin::kMachine}},
             "きょうかいさではたらく");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(Joined(editor_), "今日|会査|で|働く");
  // The character before the right edge.
  ASSERT_TRUE(editor_.OpenAtEdge());
  ASSERT_TRUE(Delete(/*before=*/true));
  EXPECT_TRUE(editor_.caret_inside());
  EXPECT_EQ(Joined(editor_), "今日|かい|で|働く");
  EXPECT_EQ(editor_.GetView().cursor, 4);
  ASSERT_TRUE(Type("しゃ"));
  EXPECT_EQ(Joined(editor_), "今日|かいしゃ|で|働く");
  // Space converts it, and selects it.
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(editor_.state(), State::kSelecting);
  EXPECT_FALSE(editor_.menu_open());
  EXPECT_EQ(editor_.focus(), 1);
  EXPECT_EQ(Joined(editor_), "今日|会社|で|働く");
}

TEST_F(LiveEditorTest, LeavingTheInside) {
  auto inside = [&] {
    StartWith("わたしのなまえ");
    ASSERT_TRUE(Move(+1));
    ASSERT_TRUE(Move(+1));  // の
    ASSERT_TRUE(Done(editor_.OpenAtEdge()));
    ASSERT_TRUE(Type("は"));
    ASSERT_EQ(Joined(editor_), "私|のは|名前");
  };
  inside();
  ASSERT_TRUE(Move(+1));
  EXPECT_EQ(editor_.focus(), 2);
  inside();
  ASSERT_TRUE(Move(-1));
  EXPECT_EQ(editor_.focus(), 0);
  inside();
  ASSERT_TRUE(Done(editor_.CaretToEnd()));
  EXPECT_FALSE(editor_.caret_inside());
  EXPECT_EQ(editor_.GetView().cursor, 5);
  inside();
  EXPECT_EQ(CommitAll().text, "私のは名前");
  EXPECT_FALSE(editor_.active());
}

TEST_F(LiveEditorTest, DeletingAfterTheEdge) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(editor_.OpenAtEdge());
  ASSERT_TRUE(Delete(/*before=*/false));
  EXPECT_EQ(Joined(editor_), "わたし|名前");
  EXPECT_EQ(editor_.CaretPosition(), 3);
  // The same character after it: the caret does not move.
  StartWith("のののの");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(editor_.OpenAtEdge());
  ASSERT_TRUE(Delete(/*before=*/false));
  EXPECT_EQ(editor_.CaretPosition(), 1);
}

TEST_F(LiveEditorTest, DeletingOnOpensTheBlockBefore) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(editor_.OpenAtEdge());
  ASSERT_TRUE(Delete(/*before=*/true));
  EXPECT_EQ(Joined(editor_), "私|名前");  // nothing in the open one
  EXPECT_EQ(editor_.GetView().cursor, 1);
  ASSERT_TRUE(Delete(/*before=*/true));
  EXPECT_EQ(Joined(editor_), "わた|名前");
  EXPECT_EQ(editor_.GetView().cursor, 2);
}

TEST_F(LiveEditorTest, TheCaretAtTheStart) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Done(editor_.CaretToStart()));
  EXPECT_EQ(Joined(editor_), "私|の|名前");
  EXPECT_EQ(editor_.GetView().cursor, 0);
  EXPECT_EQ(editor_.TransliterationTarget(), std::nullopt);
  EXPECT_FALSE(editor_.ShowTargetAs("x"));
  ASSERT_TRUE(Done(editor_.CaretToStart()));
  EXPECT_EQ(editor_.blocks().size(), 4);
  ASSERT_TRUE(Type("は"));
  EXPECT_EQ(Joined(editor_), "は|私|の|名前");
  // From the start: a phrase from the first character; the caret to the
  // end.
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Done(editor_.CaretToStart()));
  ASSERT_TRUE(Resize(+1));
  EXPECT_EQ(editor_.blocks()[0].reading, "わ");
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Done(editor_.CaretToStart()));
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(Joined(editor_), "私の名前");
  // Leaving it: nothing is left of it.
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Done(editor_.CaretToStart()));
  ASSERT_TRUE(Move(+1));
  EXPECT_EQ(editor_.focus(), 0);
  EXPECT_EQ(editor_.blocks().size(), 3);
}

// F6-F10.

TEST_F(LiveEditorTest, ShowingTheSelectedBlockAsAnotherScript) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Move(+1));
  ASSERT_EQ(editor_.TransliterationTarget(), std::optional<size_t>(1));
  EXPECT_FALSE(editor_.ShowTargetAs(""));
  EXPECT_TRUE(Done(editor_.ShowTargetAs("ノ")));
  EXPECT_EQ(Joined(editor_), "私|ノ|名前");
  EXPECT_EQ(editor_.focus(), 1);
  EXPECT_EQ(editor_.blocks()[1].origin, Origin::kUser);
  provider_.words["の"] = "之";
  EXPECT_FALSE(Refresh());
  EXPECT_EQ(Joined(editor_), "私|ノ|名前");
  // With the menu open it is closed.
  ASSERT_TRUE(Convert(+1));
  EXPECT_TRUE(Done(editor_.ShowTargetAs("ノ")));
  EXPECT_FALSE(editor_.menu_open());
  // The open block: selected.
  ASSERT_TRUE(Done(editor_.OpenAtEdge()));
  EXPECT_TRUE(Done(editor_.ShowTargetAs("ﾉ")));
  EXPECT_EQ(editor_.state(), State::kSelecting);
  EXPECT_EQ(Joined(editor_), "私|ﾉ|名前");
}

// Committing.

TEST_F(LiveEditorTest, EnterTwiceCommitsWhatIsShown) {
  StartWith("けんこう");
  ASSERT_TRUE(Resize(-1));
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(Joined(editor_), "県|校");
  const std::string shown = editor_.Shown();
  const LiveEditor::Committed first = Commit();
  EXPECT_EQ(first.text, "県");
  EXPECT_EQ(first.reading_chars, 2);
  EXPECT_EQ(first.following, "こう");
  EXPECT_EQ(editor_.state(), State::kComposing);
  EXPECT_TRUE(editor_.NeededForComposing());
  provider_.words["こう"] = "高";
  EXPECT_FALSE(Refresh());
  EXPECT_EQ(first.text + Commit().text, shown);
  EXPECT_FALSE(editor_.active());
  EXPECT_EQ(CommitAll().text, "");
}

TEST_F(LiveEditorTest, EnterOnceCommitsAllThatIsShown) {
  StartWith("けんこうです");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Resize(-1));
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(Joined(editor_), "県|校|です");
  const LiveEditor::Committed committed = CommitAll();
  EXPECT_EQ(committed.text, "県校です");
  EXPECT_EQ(committed.reading_chars, 6);
  EXPECT_EQ(SpansText(committed.blocks), "けん:県|こう:校|です:です");
  EXPECT_EQ(SpansText(committed.original), "けんこう:健康|です:です");
  EXPECT_EQ(committed.blocks[0].origin, Origin::kUser);
  EXPECT_FALSE(editor_.active());
}

TEST_F(LiveEditorTest, CommittingTheFirstBlocksWhileComposing) {
  StartWith("わたしのなまえ");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  ASSERT_TRUE(Return());
  EXPECT_TRUE(editor_.CommitFirst(3).text.empty());  // not all of it
  provider_.ready = false;
  ASSERT_TRUE(Type("はなかの"));
  EXPECT_EQ(Committing(editor_.CommitFirst(2)).text, "私の");
  EXPECT_EQ(editor_.state(), State::kComposing);
  // The conversion on its way is of more than what is left.
  provider_.ready = true;
  for (int i = 0; i < 4; ++i) Refresh();
  Check();
  EXPECT_EQ(editor_.Shown(), "名前は中野");
}

// What was shown before any change (zenz_learning.md §2: S0).

TEST_F(LiveEditorTest, TheOriginalIsWhatWasShownBeforeAnyChange) {
  StartWith("けんこうです");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Resize(-1));
  ASSERT_TRUE(Resize(-1));
  EXPECT_EQ(SpansText(editor_.Original()), "けんこう:健康|です:です");
  const LiveEditor::Committed first = Commit();
  EXPECT_EQ(SpansText(first.blocks), "けん:県");
  EXPECT_EQ(first.original_offset, 0);
  const LiveEditor::Committed second = Commit();
  EXPECT_EQ(SpansText(second.blocks), "こう:校|です:です");
  EXPECT_EQ(SpansText(second.original), "けんこう:健康|です:です");
  EXPECT_EQ(second.original_offset, 2);

  // A candidate chosen with Space before: what was shown before that; if of
  // another reading, what is shown.
  editor_.Start(provider_.Convert("けんこう"), "",
                {{"けんこう", "建工", Origin::kMachine}});
  EXPECT_EQ(SpansText(editor_.Original()), "けんこう:建工");
  editor_.Start(provider_.Convert("けんこう"), "",
                {{"けん", "県", Origin::kMachine}});
  EXPECT_EQ(SpansText(editor_.Original()), "けんこう:健康");
}

TEST_F(LiveEditorTest, TypedTextIsInTheOriginalOnceDisplayed) {
  StartWith("わたし");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  ASSERT_TRUE(Return());
  provider_.ready = false;
  ASSERT_TRUE(Type("のなまえ"));
  EXPECT_EQ(SpansText(editor_.Original()), "わたし:私|のなまえ:のなまえ~");
  provider_.ready = true;
  Refresh();
  EXPECT_EQ(SpansText(editor_.Original()), "わたし:私|の:の|なまえ:名前");
}

// Voice blocks (voice_segments.md).

TEST_F(LiveEditorTest, VoiceBlocksStayAsRecognized) {
  for (const bool keep_fixed : {true, false}) {
    SCOPED_TRACE(keep_fixed);
    provider_.keep_fixed = keep_fixed;
    StartShown(WithVoice(provider_), kSentence);
    ASSERT_TRUE(Move(+1));
    ASSERT_TRUE(Resize(-1));
    // The block is the user's; the rest is converted around the other.
    EXPECT_EQ(Joined(editor_), "私|の|ナマエは|中野|です");
    EXPECT_EQ(provider_.last_fixed,
              std::vector<FixedSpan>({{1, "なまえは", "ナマエは"}}));
    EXPECT_EQ(editor_.blocks()[2].origin, Origin::kWord);
    // Typed on after it.
    ASSERT_TRUE(Type("は"));
    EXPECT_EQ(editor_.blocks()[2].display, "ナマエは");
  }
}

TEST_F(LiveEditorTest, OneSpaceGoesBackToWhatWasRecognized) {
  provider_.user_words["なまえは"] = "なまえ派";
  StartShown(WithVoice(provider_), kSentence);
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "わたしの|名前は|中野|です");
  EXPECT_EQ(editor_.GetView().candidates,
            std::vector<std::string>(
                {"ナマエは", "名前は", "なまえ派", "なまえは", "なまえは*"}));
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "わたしの|なまえ派|中野|です");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Move(-1));
  ASSERT_TRUE(Convert(+1));
  EXPECT_EQ(Joined(editor_), "わたしの|名前は|中野|です");
}

TEST_F(LiveEditorTest, AVoiceResultPutAfterWhatWasFixed) {
  StartWith("わたし");
  ASSERT_TRUE(Move(+1));
  ASSERT_TRUE(Convert(+1));
  reading_ += "なまえは";
  ASSERT_TRUE(Done(editor_.Append({Voice("なまえは", "ナマエは")})));
  EXPECT_EQ(editor_.state(), State::kComposing);
  EXPECT_EQ(Joined(editor_), "わたし|ナマエは");
  ASSERT_TRUE(Type("なかの"));
  EXPECT_EQ(Joined(editor_), "わたし|ナマエは|中野");
}

// Random keys: after each, the rules hold.

TEST_F(LiveEditorTest, RandomOperationsKeepTheRules) {
  RunRandomOperations(/*to_block=*/true);
}

TEST_F(LiveEditorTest, RandomOperationsKeepTheRulesCommittingAll) {
  RunRandomOperations(/*to_block=*/false);
}

void LiveEditorTest::RunRandomOperations(const bool to_block) {
  std::mt19937 random(20261217);
  const std::vector<std::string> readings = {kSentence, "けんこう", "なまえ"};
  // The blocks that are not the machine's, as they are.
  auto kept = [&] {
    std::vector<std::string> out;
    size_t pos = 0;
    for (const Span& b : editor_.blocks()) {
      if (b.origin != Origin::kMachine && !b.interim) {
        out.push_back(absl::StrCat(pos, b.reading, ":", b.display));
      }
      pos += Util::CharsLen(b.reading);
    }
    return out;
  };
  // (A resized block whose conversion came is settled now too.)
  auto still = [&](const std::vector<std::string>& fixed) {
    const std::vector<std::string> now = kept();
    for (const std::string& b : fixed) {
      EXPECT_TRUE(std::find(now.begin(), now.end(), b) != now.end()) << b;
    }
  };
  for (int round = 0; round < 2000; ++round) {
    SCOPED_TRACE(absl::StrCat("round ", round));
    const std::string reading = readings[round % readings.size()];
    provider_.keep_fixed = random() % 2 == 0;
    if (round % 5 == 4) {
      std::vector<Span> chosen = provider_.Convert(reading);
      for (Span& span : chosen) span.origin = Origin::kUser;
      StartShown(chosen, reading);
    } else if (round % 2 == 1) {
      StartShown(WithVoice(provider_), kSentence);
    } else {
      StartWith(reading);
    }
    std::string trace;
    for (int step = 0; step < 40 && editor_.active(); ++step) {
      provider_.ready = random() % 2 == 0;
      provider_.peek_ready = random() % 2 == 0;
      const bool repeat = random() % 4 == 0;
      const int direction = random() % 2 ? 1 : -1;
      const std::string before = editor_.Shown();
      const State state = editor_.state();
      const bool menu = editor_.menu_open();
      const std::vector<std::string> fixed = kept();
      const int op = random() % 13;
      absl::StrAppend(&trace, op, direction > 0 ? "+" : "-", repeat ? "r" : "",
                      provider_.ready ? "" : "w", " ");
      SCOPED_TRACE(absl::StrCat(trace, " before ", SpansText(editor_.blocks())));
      switch (op) {
        case 0:
        case 1:
          Move(direction, repeat);
          still(fixed);
          break;
        case 2:
        case 3:
          Resize(direction, repeat);
          // At least one character (an empty block: the caret's only).
          if (editor_.state() == State::kSelecting) {
            for (const Span& b : editor_.blocks()) EXPECT_NE(b.reading, "");
          }
          break;
        case 4:
          Convert(direction);
          break;
        case 5: {
          // Only what may be replaced changes: nothing of the user's or
          // voice, and nothing when only back to composing (R3, R5).
          const size_t focus = editor_.focus();
          const std::string selected =
              menu ? editor_.blocks()[focus].display : "";
          Refresh();
          Check();
          still(fixed);
          if (menu) EXPECT_EQ(editor_.blocks()[editor_.focus()].display, selected);
          break;
        }
        case 6: {
          const LiveEditor::Committed c = to_block ? Commit() : CommitAll();
          EXPECT_TRUE(before.starts_with(c.text));  // R2
          if (!to_block) {
            EXPECT_EQ(c.text, before);
            EXPECT_FALSE(editor_.active());
          } else if (editor_.active()) {
            EXPECT_EQ(c.text + editor_.Shown(), before);
            Refresh();
            EXPECT_EQ(c.text + editor_.Shown(), before);
          }
          break;
        }
        case 7:
        case 8: {
          // At the end from selecting (R7), and nothing fixed changes.
          const bool at_end =
              state == State::kSelecting || !editor_.caret_inside();
          Type("な");
          if (at_end) {
            EXPECT_TRUE(reading_.ends_with("な"));
            EXPECT_FALSE(editor_.caret_inside());
            still(fixed);
          }
          break;
        }
        case 9:
          if (state == State::kSelecting) {
            Return();
            if (!menu) EXPECT_EQ(editor_.Shown(), before);
            const std::string now = editor_.Shown();
            Refresh();
            EXPECT_EQ(editor_.Shown(), now);
          } else {
            Delete(/*before=*/true);
          }
          break;
        case 10:
          if (state != State::kSelecting) break;
          editor_.OpenAtEdge();
          Delete(/*before=*/direction > 0);
          break;
        case 11:
          Done(direction > 0 ? editor_.CaretToStart() : editor_.CaretToEnd());
          break;
        case 12:
          Done(direction > 0 ? editor_.FocusFirst() : editor_.FocusLast());
          break;
      }
      ASSERT_FALSE(HasFailure());
    }
    if (!editor_.active()) continue;
    // Committing until done gives exactly what is shown.
    const std::string shown = editor_.Shown();
    std::string committed;
    for (int i = 0; i < 100 && editor_.active(); ++i) {
      committed += to_block ? Commit().text : CommitAll().text;
    }
    EXPECT_EQ(committed, shown);
  }
}

}  // namespace
}  // namespace live
}  // namespace mozc
