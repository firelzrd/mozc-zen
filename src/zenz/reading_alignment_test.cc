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

#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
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

}  // namespace
}  // namespace mozc::zenz
