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

#include "zenz/reading_alignment.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "base/util.h"
#include "testing/gunit.h"

namespace mozc::zenz {
namespace {

std::vector<std::string> Values(
    const std::optional<std::vector<AlignedSpan>>& spans) {
  std::vector<std::string> out;
  for (const AlignedSpan& s : *spans) out.push_back(s.key + "=" + s.value);
  return out;
}

TEST(ReadingAlignmentTest, SplitsAtSpans) {
  auto spans = AlignToSpans("いれたてのおちゃ", "淹れたてのお茶",
                            {"いれたての", "おちゃ"});
  ASSERT_TRUE(spans.has_value());
  EXPECT_EQ(Values(spans), (std::vector<std::string>{"いれたての=淹れたての",
                                                     "おちゃ=お茶"}));
}

TEST(ReadingAlignmentTest, DifferentSegmentationOfTheSameReading) {
  auto spans = AlignToSpans("おちゃにいれたてがあつい", "お茶に入れた手が熱い",
                            {"おちゃに", "いれたてが", "あつい"});
  ASSERT_TRUE(spans.has_value());
  EXPECT_EQ(Values(spans),
            (std::vector<std::string>{"おちゃに=お茶に", "いれたてが=入れた手が",
                                      "あつい=熱い"}));
}

TEST(ReadingAlignmentTest, MergesSpansSplitInsideKanji) {
  // Where a kanji run starts or ends inside it is unknown, so a Mozc
  // boundary inside 今日晴 cannot be kept.
  auto spans = AlignToSpans("きょうはれ", "今日晴", {"きょ", "うはれ"});
  ASSERT_TRUE(spans.has_value());
  ASSERT_EQ(spans->size(), 1);
  EXPECT_EQ((*spans)[0].value, "今日晴");
}

TEST(ReadingAlignmentTest, KatakanaAndPunctuation) {
  auto spans = AlignToSpans("からだが、まだがんばれる", "からだが、まだ頑張れる",
                            {"からだが", "、", "まだ", "がんばれる"});
  ASSERT_TRUE(spans.has_value());
  EXPECT_EQ(Values(spans),
            (std::vector<std::string>{"からだが=からだが", "、=、", "まだ=まだ",
                                      "がんばれる=頑張れる"}));
  auto kata = AlignToSpans("かえる", "カエル", {"かえる"});
  ASSERT_TRUE(kata.has_value());
  EXPECT_EQ((*kata)[0].value, "カエル");
}

TEST(ReadingAlignmentTest, KeepsTheTypedWidthOfSymbols) {
  auto spans = AlignToSpans("（ごじゅつ）", "(後述)", {"（ごじゅつ）"});
  ASSERT_TRUE(spans.has_value());
  EXPECT_EQ((*spans)[0].value, "（後述）");
}

TEST(ReadingAlignmentTest, MatchSymbolForms) {
  EXPECT_EQ(MatchSymbolForms("晴れますか?", "はれますか？"), "晴れますか？");
  EXPECT_EQ(MatchSymbolForms("何時?会議", "なんじ?かいぎ"), "何時?会議");
  EXPECT_EQ(MatchSymbolForms("(後述)", "（ごじゅつ）"), "（後述）");
  EXPECT_EQ(MatchSymbolForms("A-B", "えー"), "A-B");
}

TEST(ReadingAlignmentTest, FailsOnMismatchedKana) {
  EXPECT_FALSE(AlignToSpans("いれた", "入れる", {"いれた"}).has_value());
}

TEST(ReadingAlignmentTest, IterationMarkConsumesReading) {
  // 々 (U+3005) is in the CJK punctuation block but is written for reading.
  auto spans = AlignToSpans("ひとびとがじょじょに", "人々が徐々に",
                            {"ひとびとが", "じょじょに"});
  ASSERT_TRUE(spans.has_value());
  EXPECT_EQ(Values(spans), (std::vector<std::string>{"ひとびとが=人々が",
                                                     "じょじょに=徐々に"}));
  EXPECT_TRUE(AlignToSpans("しめきり", "〆切", {"しめきり"}).has_value());
}

// One span per reading character, as ZenzSupplementalModel aligns a greedy
// output; pieces come out merged where a boundary is ambiguous.
std::vector<std::string> PerChar(absl::string_view reading) {
  std::vector<std::string> chars;
  while (!reading.empty()) {
    size_t n = 0;
    Util::Utf8ToCodepoint(reading, &n);
    n = std::max<size_t>(n, 1);
    chars.emplace_back(reading.substr(0, n));
    reading.remove_prefix(n);
  }
  return chars;
}

TEST(ReadingAlignmentTest, LatinRunStandsForItsReadingAsOneUnit) {
  struct Case {
    absl::string_view reading;
    absl::string_view value;
    std::vector<std::string> pieces;  // empty: no alignment
  };
  const Case kCases[] = {
      // A run needs fewer reading characters than it has letters.
      {"くらうどにきく", "Claudeに聞く",
       {"くらうど=Claude", "に=に", "き=聞", "く=く"}},
      {"ぐーぐるでけんさく", "Googleで検索",
       {"ぐーぐる=Google", "で=で", "けんさく=検索"}},
      // Joiners inside names belong to the run.
      {"らずべりーぱいでうごかす", "Raspberry Piで動かす",
       {"らずべりーぱい=Raspberry Pi", "で=で", "うご=動", "か=か", "す=す"}},
      {"しーぷらすぷらすでかく", "C++で書く",
       {"しーぷらすぷらす=C++", "で=で", "か=書", "く=く"}},
      {"のーどじぇいえすの", "Node.jsの", {"のーどじぇいえす=Node.js", "の=の"}},
      // Letters and digits are one run; full-width is the same.
      {"うぃんどうずじゅういちに", "Windows 11に",
       {"うぃんどうずじゅういち=Windows 11", "に=に"}},
      {"せんえん", "1000円", {"せんえん=1000円"}},
      {"ぐーぐるで", "Ｇｏｏｇｌｅで", {"ぐーぐる=Ｇｏｏｇｌｅ", "で=で"}},
      // Mixed: two runs.
      {"ぱいそんとじゃばすくりぷと", "PythonとJavaScript",
       {"ぱいそん=Python", "と=と", "じゃばすくりぷと=JavaScript"}},
      // A run followed by kanji: where one ends is unknown, as in a kanji
      // run.
      {"ぱいそんげんごで", "Python言語で", {"ぱいそんげんご=Python言語", "で=で"}},
      // At most six reading characters per character...
      {"えーあいにきいてみたらわかった", "AI", {}},
      // ... and at least one per three: a run does not stand for almost
      // nothing.
      {"ぐーぐる", "Googleeeeeeeeeeeeeee", {}},
      {"ぐーぐる", "Googleeeeee", {"ぐーぐる=Googleeeeee"}},
      // Kana after a run must still match.
      {"くらうどにきく", "Claudeで聞く", {}},
      // A joiner does not start a run: it stands for itself.
      {"ぐーぐる", " Google", {}},
      {"ぐーぐる", "Google/", {}},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.value);
    const std::optional<std::vector<AlignedSpan>> spans =
        AlignToSpans(c.reading, c.value, PerChar(c.reading));
    if (c.pieces.empty()) {
      EXPECT_FALSE(spans.has_value());
    } else {
      ASSERT_TRUE(spans.has_value());
      EXPECT_EQ(Values(spans), c.pieces);
    }
  }
}

TEST(ReadingAlignmentTest, TypedLatinKeepsItsWidth) {
  // Typed letters match one to one where they can.
  auto spans = AlignToSpans("ｇｏｏｇｌｅで", "googleで", {"ｇｏｏｇｌｅで"});
  ASSERT_TRUE(spans.has_value());
  EXPECT_EQ((*spans)[0].value, "ｇｏｏｇｌｅで");
}

TEST(ReadingAlignmentTest, PunctuationOrBrackets) {
  EXPECT_TRUE(IsPunctuationOrBrackets("/"));
  EXPECT_TRUE(IsPunctuationOrBrackets("（"));
  EXPECT_TRUE(IsPunctuationOrBrackets("」。"));
  EXPECT_FALSE(IsPunctuationOrBrackets(""));
  EXPECT_FALSE(IsPunctuationOrBrackets("々"));
  EXPECT_FALSE(IsPunctuationOrBrackets("あ"));
  EXPECT_FALSE(IsPunctuationOrBrackets("A"));
  EXPECT_FALSE(IsPunctuationOrBrackets("（あ"));
}

// Appends `pieces` in turn while they fit; how many did.
int Fitting(absl::string_view reading, std::vector<std::string> pieces) {
  ReadingPrefix prefix(reading);
  int n = 0;
  for (const std::string& piece : pieces) {
    if (!prefix.CanAppend(piece)) break;
    prefix.Append(piece);
    ++n;
  }
  return n;
}

TEST(ReadingPrefixTest, SymbolsOnlyForThemselves) {
  // xsmall's greedy output for AJIMEE row 0 ("正意識" and 16 slashes): no
  // slash is typed, the bracket is.
  constexpr absl::string_view kReading = "だんせいゆういのせいいしき（";
  EXPECT_EQ(Fitting(kReading, {"男", "性", "優", "位", "の", "正", "意", "識",
                               "/", "/"}),
            8);
  EXPECT_EQ(Fitting(kReading, {"男", "性", "優", "位", "の", "正", "意", "識",
                               "（"}),
            9);
  // Width does not matter, as in AlignToSpans.
  EXPECT_EQ(Fitting(kReading, {"男性優位の正意識", "("}), 2);
  // A second closing bracket where one is typed.
  EXPECT_EQ(Fitting("あり（こうじゅつ）", {"あり", "（", "後述", "）", "）"}),
            4);
}

TEST(ReadingPrefixTest, NothingPastTheReading) {
  // Katakana stands for the same kana; past the reading, nothing fits.
  EXPECT_EQ(Fitting("た", {"タ", "ノ"}), 1);
  EXPECT_EQ(Fitting("た", {"た", "の"}), 1);
  EXPECT_EQ(Fitting("た", {"た", "多"}), 1);
  // Kanji consume one to six characters.
  EXPECT_EQ(Fitting("さん", {"産", "産"}), 2);
  EXPECT_EQ(Fitting("さん", {"産", "産", "産"}), 2);
  EXPECT_EQ(Fitting("ばしょ", {"場所"}), 1);
  // Kana must match.
  EXPECT_EQ(Fitting("いれた", {"入", "れ", "る"}), 2);
}

TEST(ReadingPrefixTest, LatinRuns) {
  struct Case {
    absl::string_view reading;
    std::vector<std::string> pieces;
    int fitting;
  };
  const Case kCases[] = {
      // "Claude" (6 letters) for くらうど (4 kana) leaves the rest of the
      // reading for に聞く.
      {"くらうどにきく", {"Cl", "aude", "に", "聞", "く"}, 5},
      {"ぐーぐるでけんさく", {"Google", "で", "検索"}, 3},
      {"らずべりーぱいでうごかす", {"Ras", "pberry", " Pi", "で", "動", "かす"},
       6},
      {"ぱいそんのこーどをかく", {"Python", "の", "コード", "を", "書く"}, 5},
      // A run not finished yet can end anywhere its length allows.
      {"くらうどに", {"Cla", "に"}, 2},
      {"くらうどに", {"Cla", "ude", "に"}, 3},
      // A run followed by kanji.
      {"ぱいそんげんご", {"Python", "言語"}, 2},
      // At least one reading character per three run characters.
      {"ぐーぐる", {"Google", "eeeeee", "e"}, 2},
      // At most six per character.
      {"えーあいにきいてみた", {"AI", "に"}, 2},
      // Kana after the run must match.
      {"くらうどにきく", {"Claude", "で"}, 1},
      // Joiners only inside a run; other symbols stand for themselves.
      {"ぐーぐる", {" ", "Google"}, 0},
      {"ぐーぐる", {"Google", "/"}, 1},
      // Untyped sentence punctuation at the end.
      {"ぐーぐる", {"Google", "。"}, 2},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.reading);
    EXPECT_EQ(Fitting(c.reading, c.pieces), c.fitting);
  }
}

TEST(ReadingPrefixTest, UntypedSentencePunctuationOnlyAtTheEnd) {
  // Stripped by the caller at the end of the output.
  EXPECT_EQ(Fitting("たべる", {"食べる", "。"}), 2);
  EXPECT_EQ(Fitting("たべる", {"食べる", "！", "?"}), 3);
  // Not before more text.
  EXPECT_EQ(Fitting("たべる", {"食べ", "、", "る"}), 2);
  // Typed, anywhere.
  EXPECT_EQ(Fitting("はい、たべる", {"はい", "、", "食べる"}), 3);
  // Brackets are not sentence punctuation.
  EXPECT_EQ(Fitting("たべる", {"食べる", "」"}), 1);
}

TEST(ReadingPrefixTest, Restrict) {
  ReadingPrefix p("あゆみちゃん");
  p.Append("歩");
  EXPECT_EQ(p.Ends(), (std::vector<size_t>{1, 2, 3, 4, 5, 6}));
  EXPECT_FALSE(p.Restrict(std::vector<size_t>{0}));  // not reachable
  EXPECT_TRUE(p.Restrict(std::vector<size_t>{3}));
  EXPECT_EQ(p.Ends(), (std::vector<size_t>{3}));
  EXPECT_FALSE(p.CanAppend("み"));
  EXPECT_TRUE(p.CanAppend("ちゃん"));
}

TEST(ReadingPrefixTest, RestrictKeepsTheLatinRun) {
  ReadingPrefix p("わいふぁい");
  p.Append("Wi");
  EXPECT_EQ(p.Ends(), (std::vector<size_t>{1, 2, 3, 4, 5}));
  ASSERT_TRUE(p.Restrict(std::vector<size_t>{2}));
  // The run goes on: the joiner continues it (a new run could not start
  // with it), and its third character is not one that must consume.
  EXPECT_TRUE(p.CanAppend("-"));
  p.Append("-Fi");
  EXPECT_EQ(p.Ends(), (std::vector<size_t>{3, 4, 5}));
  ASSERT_TRUE(AlignToSpans("わいふぁい", "Wi-Fi", {"わい", "ふぁい"}));
  // After a pin at the end of kana, a joiner is punctuation.
  ReadingPrefix q("わいふぁい");
  q.Append("わい");
  ASSERT_TRUE(q.Restrict(std::vector<size_t>{2}));
  EXPECT_FALSE(q.CanAppend("-"));
}

}  // namespace
}  // namespace mozc::zenz
