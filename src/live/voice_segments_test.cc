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


#include "live/voice_segments.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "testing/gunit.h"

namespace mozc {
namespace live {
namespace {

using Kind = VoiceSegment::Kind;
using Role = VoicePiece::Role;

// The reverse conversion of the texts it knows; other texts fail.
ReverseConversion FakeReverse(
    std::map<std::string, std::vector<ReversePhrase>> phrases) {
  return [phrases](const std::string& text)
             -> std::optional<std::vector<ReversePhrase>> {
    const auto it = phrases.find(text);
    if (it == phrases.end()) return std::nullopt;
    return it->second;
  };
}

class FakeWords : public UserWordLookup {
 public:
  explicit FakeWords(std::vector<UserWord> words) : words_(std::move(words)) {}
  std::vector<UserWord> LookupPrefix(
      const std::string& reading) const override {
    std::vector<UserWord> found;
    for (const UserWord& word : words_) {
      if (absl::StartsWith(reading, word.reading)) found.push_back(word);
    }
    return found;
  }

 private:
  std::vector<UserWord> words_;
};

UserWord Word(std::string reading, std::string surface,
              WordPriority priority = WordPriority::kMid) {
  return {std::move(reading), std::move(surface), priority};
}

// A phrase with its content word (the rest: function words).
ReversePhrase P(std::string surface, std::string reading,
                std::string content_surface, std::string content_reading) {
  return {std::move(surface), std::move(reading), std::move(content_surface),
          std::move(content_reading)};
}
// A phrase that is all content.
ReversePhrase P(std::string surface, std::string reading) {
  return {surface, reading, surface, reading};
}

// The blocks in short: "surface/reading" for kAsr, "[surface/reading<asr]"
// (with "!" for 高) for kWord, "(surface)" for kOpaque, joined by " ".
std::string Show(const std::vector<VoiceSegment>& segments) {
  std::string out;
  for (const VoiceSegment& s : segments) {
    if (!out.empty()) out += " ";
    switch (s.kind) {
      case Kind::kAsr:
        absl::StrAppend(&out, s.surface, "/", s.reading);
        break;
      case Kind::kWord:
        absl::StrAppend(&out, "[", s.surface, "/", s.reading, "<", s.asr,
                        s.word_priority == WordPriority::kHigh ? "!" : "",
                        "]");
        break;
      case Kind::kOpaque:
        absl::StrAppend(&out, "(", s.surface, ")");
        break;
    }
  }
  return out;
}

std::string ShowPieces(const AlignedText& text) {
  std::string out;
  for (const VoicePiece& p : text.pieces) {
    if (!out.empty()) out += " ";
    if (p.phrase_start) out += "|";
    out += p.role == Role::kContent    ? "C:"
           : p.role == Role::kFunction ? "F:"
                                       : "O:";
    absl::StrAppend(&out, p.surface, "/", p.reading);
  }
  return out;
}

TEST(VoiceSegmentsTest, AlignReverse) {
  const ReverseConversion reverse = FakeReverse({
      {"私の名前は", {P("私の", "わたしの", "私", "わたし"),
                      P("名前は", "なまえは", "名前", "なまえ")}},
      {"Claudeを使う",
       {P("Claudeを", "Claudeを", "Claude", "Claude"), P("使う", "つかう")}},
      {"3時です", {P("3時です", "3じです", "3時", "3じ")}},
      {"ABCの3時", {P("ABCの", "えいびーしーの", "ABC", "えいびーしー"),
                     P("3", "さん"), P("時", "じ")}},
      {"２０２４年", {P("２０２４", "にぜろによん"), P("年", "ねん")}},
      {"☀だ", {P("☀だ", "はれだ", "☀", "はれ")}},
      {"クロード、", {P("クロード", "クロード"), P("、", "、")}},
      {"ねー。", {P("ねー。", "ねー。")}},
      {"だった", {P("だった", "だった", "", "")}},
      {"だよね", {P("だよね", "だよね", "だよね", "だよ")}},
      {"書いた", {P("書いた", "かいた", "書いた", "かい")}},
      {"今日", {}},
      {"明日", {P("明", "あ")}},
      {"昨日", {P("", "き"), P("昨日", "きのう")}},
  });
  struct Case {
    std::string text;
    std::string pieces;
    std::string reading;
  };
  const Case cases[] = {
      {"私の名前は", "|C:私/わたし F:の/の |C:名前/なまえ F:は/は",
       "わたしのなまえは"},
      // Latin letters are read as written, the particle after them is not.
      {"Claudeを使う", "|O:Claude/Claude F:を/を |C:使う/つかう",
       "Claudeをつかう"},
      // A digit in the reading: the content word is opaque.
      {"3時です", "|O:3時/3時 F:です/です", "3時です"},
      // Latin letters, digits and emoji even where they are read.
      {"ABCの3時", "|O:ABC/ABC F:の/の |O:3/3 |C:時/じ", "ABCの3じ"},
      {"２０２４年", "|O:２０２４/２０２４ |C:年/ねん", "２０２４ねん"},
      {"☀だ", "|O:☀/☀ F:だ/だ", "☀だ"},
      // Katakana in the reading: opaque; punctuation is read.
      {"クロード、", "|O:クロード/クロード |C:、/、", "クロード、"},
      {"ねー。", "|C:ねー。/ねー。", "ねー。"},
      // The content word not known: one piece that ends no word.
      {"だった", "|F:だった/だった", "だった"},
      {"だよね", "|F:だよね/だよね", "だよね"},
      {"書いた", "|F:書いた/かいた", "かいた"},
      // The reverse conversion fails (nothing, not of the text, a phrase
      // without a surface, no result): all of it one opaque piece.
      {"今日", "|O:今日/今日", "今日"},
      {"明日", "|O:明日/明日", "明日"},
      {"昨日", "|O:昨日/昨日", "昨日"},
      {"一昨日", "|O:一昨日/一昨日", "一昨日"},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.text);
    const AlignedText aligned = AlignReverse(c.text, reverse);
    EXPECT_EQ(aligned.surface, c.text);
    EXPECT_EQ(ShowPieces(aligned), c.pieces);
    EXPECT_EQ(aligned.reading, c.reading);
  }
  EXPECT_TRUE(AlignReverse("", reverse).pieces.empty());
}

TEST(VoiceSegmentsTest, WordBoundaries) {
  const AlignedText aligned = AlignReverse(
      "私の名前は",
      FakeReverse({{"私の名前は", {P("私の", "わたしの", "私", "わたし"),
                                    P("名前は", "なまえは", "名前",
                                      "なまえ")}}}));
  // Boundaries: |私|の|名前|は|
  EXPECT_TRUE(aligned.IsWordStart(0));
  EXPECT_FALSE(aligned.IsWordStart(1));
  EXPECT_TRUE(aligned.IsWordStart(2));
  EXPECT_FALSE(aligned.IsWordStart(3));
  EXPECT_FALSE(aligned.IsWordStart(4));
  EXPECT_FALSE(aligned.IsWordEnd(0));
  EXPECT_TRUE(aligned.IsWordEnd(1));
  EXPECT_FALSE(aligned.IsWordEnd(2));
  EXPECT_TRUE(aligned.IsWordEnd(3));
  EXPECT_FALSE(aligned.IsWordEnd(4));
}

TEST(VoiceSegmentsTest, IsReadable) {
  for (const char32_t c : std::u32string(U"あをんゔゝー・、。「」『』〜！？（）＃　…‥")) {
    EXPECT_TRUE(IsReadable(c)) << static_cast<int>(c);
  }
  for (const char32_t c : std::u32string(U"アカ漢々〆〇aZ09０Ａ?!😀 ")) {
    EXPECT_FALSE(IsReadable(c)) << static_cast<int>(c);
  }
}

// The table of ② and ③: T, its phrases, the dictionary, the blocks.
struct SegmentCase {
  std::string name;
  std::string text;
  std::vector<ReversePhrase> phrases;
  std::vector<UserWord> words;
  std::string expected;
};

TEST(VoiceSegmentsTest, Segments) {
  using enum WordPriority;
  const std::vector<ReversePhrase> kitanokuni = {P("北の", "きたの", "北", "きた"),
                                                 P("国", "くに")};
  const std::vector<ReversePhrase> masahito = {
      P("まさひとさんは", "まさひとさんは", "まさひとさん", "まさひとさん")};
  const std::vector<ReversePhrase> kikai = {
      P("機械", "きかい"), P("学習を", "がくしゅうを", "学習", "がくしゅう"),
      P("使う", "つかう")};
  const SegmentCase cases[] = {
      // No words: the phrases as recognized.
      {"phrases", "北の国", kitanokuni, {}, "北の/きたの 国/くに"},
      // Latin letters stay as recognized, and a user word still applies to
      // the Japanese next to them.
      {"latin letters",
       "AGIを導入",
       {P("AGIを", "AGIを", "AGI", "AGI"), P("導入", "どうにゅう")},
       {Word("どうにゅう", "導入する")},
       "(AGI) を/を [導入する/どうにゅう<導入]"},
      {"latin letters, no words",
       "AGIを導入",
       {P("AGIを", "AGIを", "AGI", "AGI"), P("導入", "どうにゅう")},
       {},
       "(AGI) を/を 導入/どうにゅう"},
      // A name written in kana: the word, then the function words left.
      {"name",
       "まさひとさんは",
       {P("まさひとさんは", "まさひとさんは", "まさひと", "まさひと")},
       {Word("まさひと", "正仁")},
       "[正仁/まさひと<まさひと] さんは/さんは"},
      // The word ends inside the content word: not put.
      {"inside a content word", "まさひとさんは", masahito,
       {Word("まさひと", "正仁")}, "まさひとさんは/まさひとさんは"},
      // Up to the content word's end, the whole phrase's content.
      {"whole content", "まさひとさんは", masahito,
       {Word("まさひとさん", "正仁さん")},
       "[正仁さん/まさひとさん<まさひとさん] は/は"},
      // 北の国 is not 北野国: the word would end after a function word.
      {"not after a function word", "北の国", kitanokuni,
       {Word("きたの", "北野")}, "北の/きたの 国/くに"},
      {"ending in a function word",
       "国から",
       {P("国から", "くにから", "国", "くに")},
       {Word("くにから", "邦から")},
       "国から/くにから"},
      // Over a function word inside: a compound.
      {"over a function word", "北の国", kitanokuni,
       {Word("きたのくに", "北野国")}, "[北野国/きたのくに<北の国]"},
      {"content word", "北の国", kitanokuni, {Word("きた", "喜多")},
       "[喜多/きた<北] の/の 国/くに"},
      // A compound over a phrase boundary.
      {"compound", "機械学習を使う", kikai,
       {Word("きかいがくしゅう", "機械学習")},
       "[機械学習/きかいがくしゅう<機械学習] を/を 使う/つかう"},
      // The longest; the same length: 高, then as recognized, then the
      // first.
      {"longest", "機械学習を使う", kikai,
       {Word("きかい", "機会"), Word("きかいがくしゅう", "機械学習")},
       "[機械学習/きかいがくしゅう<機械学習] を/を 使う/つかう"},
      {"high", "機械学習を使う", kikai,
       {Word("きかい", "機会"), Word("きかい", "器械", kHigh),
        Word("きかい", "機械")},
       "[器械/きかい<機械!] 学習を/がくしゅうを 使う/つかう"},
      {"as recognized", "機械学習を使う", kikai,
       {Word("きかい", "機会"), Word("きかい", "機械")},
       "[機械/きかい<機械] 学習を/がくしゅうを 使う/つかう"},
      {"first", "機械学習を使う", kikai,
       {Word("きかい", "機会"), Word("きかい", "器械")},
       "[機会/きかい<機械] 学習を/がくしゅうを 使う/つかう"},
      {"high over as recognized", "機械学習を使う", kikai,
       {Word("きかい", "機械"), Word("きかい", "器械", kHigh)},
       "[器械/きかい<機械!] 学習を/がくしゅうを 使う/つかう"},
      // Two words; the search goes on after the first.
      {"two words", "機械学習を使う", kikai,
       {Word("きかい", "機械"), Word("がくしゅう", "学修"),
        Word("つかう", "遣う")},
       "[機械/きかい<機械] [学修/がくしゅう<学習] を/を [遣う/つかう<使う]"},
      // Not put: 低, a suppression word, suggestion-only.
      {"low", "北の国", kitanokuni, {Word("きた", "喜多", kLow)},
       "北の/きたの 国/くに"},
      {"suppressed", "北の国", kitanokuni, {Word("きた", "喜多", kSuppressed)},
       "北の/きたの 国/くに"},
      {"suggestion only",
       "北の国",
       kitanokuni,
       {{"きた", "喜多", kMid, /*suggestion_only=*/true}},
       "北の/きたの 国/くに"},
      // A word does not start inside a phrase.
      {"start", "北の国", kitanokuni, {Word("のくに", "野国")},
       "北の/きたの 国/くに"},
      // Not over an opaque piece; up to it, and after it.
      {"opaque",
       "まさ3ひとさん",
       {P("まさ", "まさ"), P("3", "3"), P("ひとさん", "ひとさん", "ひと", "ひと")},
       {Word("まさひと", "正仁"), Word("まさ", "雅"), Word("ひと", "人")},
       "[雅/まさ<まさ] (3) [人/ひと<ひと] さん/さん"},
      {"opaque phrase",
       "Claudeを使う",
       {P("Claudeを", "Claudeを", "Claude", "Claude"), P("使う", "つかう")},
       {Word("Claude", "クロード"), Word("をつかう", "を使う")},
       "(Claude) を/を 使う/つかう"},
      // A phrase whose content word is not known ends no word.
      {"content not known",
       "北の国",
       {P("北の", "きたの", "", ""), P("国", "くに")},
       {Word("きたの", "北野"), Word("きた", "喜多"),
        Word("きたのくに", "北野国")},
       "[北野国/きたのくに<北の国]"},
      // As recognized already: still the word (one block).
      {"same", "機械学習を使う", kikai, {Word("きかいがくしゅう", "機械学習")},
       "[機械学習/きかいがくしゅう<機械学習] を/を 使う/つかう"},
      // The reverse conversion failed: no words.
      {"failed", "北の国", {}, {Word("きた", "喜多")}, "(北の国)"},
  };
  for (const SegmentCase& c : cases) {
    SCOPED_TRACE(c.name);
    const ReverseConversion reverse = FakeReverse({{c.text, c.phrases}});
    const FakeWords words(c.words);
    const AlignedText aligned = AlignReverse(c.text, reverse);
    const std::vector<VoiceSegment> segments =
        SegmentVoice(aligned, MatchUserWords(aligned, words));
    std::string expected = c.expected;
    while (!expected.empty() && expected.back() == ' ') expected.pop_back();
    EXPECT_EQ(Show(segments), expected);
    EXPECT_EQ(CheckVoiceSegments(c.text, aligned, segments, words), "");
    EXPECT_EQ(VoiceSegments(c.text, reverse, words), segments);
  }
}

TEST(VoiceSegmentsTest, CheckVoiceSegments) {
  const ReverseConversion reverse =
      FakeReverse({{"北の国", {P("北の", "きたの", "北", "きた"), P("国", "くに")}}});
  const FakeWords words({Word("きた", "喜多"), Word("くに", "邦", WordPriority::kLow)});
  const AlignedText aligned = AlignReverse("北の国", reverse);
  const std::vector<VoiceSegment> good =
      SegmentVoice(aligned, MatchUserWords(aligned, words));
  ASSERT_EQ(CheckVoiceSegments("北の国", aligned, good, words), "");
  ASSERT_EQ(good.size(), 3);
  {
    // V1
    std::vector<VoiceSegment> s = good;
    s[1].reading = "が";
    EXPECT_TRUE(absl::StartsWith(
        CheckVoiceSegments("北の国", aligned, s, words), "V1"));
  }
  {
    // V2: the text, and what is shown where no word was put.
    std::vector<VoiceSegment> s = good;
    s[2].asr = s[2].surface = "邦";
    EXPECT_TRUE(absl::StartsWith(
        CheckVoiceSegments("北の国", aligned, s, words), "V2"));
    s = good;
    s[2].surface = "邦";
    EXPECT_TRUE(absl::StartsWith(
        CheckVoiceSegments("北の国", aligned, s, words), "V2"));
  }
  {
    // V3: not in the dictionary, 低, not on word boundaries.
    std::vector<VoiceSegment> s = good;
    s[0].surface = "来た";
    EXPECT_TRUE(absl::StartsWith(
        CheckVoiceSegments("北の国", aligned, s, words), "V3"));
    s = good;
    s[2] = {"くに", "邦", "国", Kind::kWord, WordPriority::kLow};
    EXPECT_TRUE(absl::StartsWith(
        CheckVoiceSegments("北の国", aligned, s, words), "V3"));
    const FakeWords more({Word("きたの", "北野")});
    s = {{"きたの", "北野", "北の", Kind::kWord}, {"くに", "国", "国"}};
    EXPECT_TRUE(absl::StartsWith(
        CheckVoiceSegments("北の国", aligned, s, more), "V3"));
  }
}

}  // namespace
}  // namespace live
}  // namespace mozc
