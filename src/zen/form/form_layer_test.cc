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
#include "zen/form/form_layer.h"

#include <cstddef>
#include <random>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "testing/gunit.h"

// The tests of docs/design_doc/form_layer.md §9, written before the
// implementation: each one that needs it is  ("fails today": the
// stubs of form_layer.cc do nothing). Enable them with
// --gtest_also_run_disabled_tests; the implementation commit removes the
// prefix.

namespace mozc::zen::form {
namespace {

// The oracle: the width pairs, written out here independently of the
// implementation (half-width/variant, canonical).
struct Pair {
  const char* variant;
  const char* canonical;
};

// ASCII 0x21-0x7E and their full-width forms U+FF01-U+FF5E, and the spaces.
std::vector<Pair> AsciiPairs() {
  std::vector<Pair> pairs;
  static std::vector<std::string>* storage = new std::vector<std::string>();
  storage->reserve(2 * 96);
  auto add = [&](char32_t variant, char canonical) {
    std::string v;
    if (variant < 0x80) {
      v.push_back(static_cast<char>(variant));
    } else if (variant < 0x10000) {
      v.push_back(static_cast<char>(0xE0 | (variant >> 12)));
      v.push_back(static_cast<char>(0x80 | ((variant >> 6) & 0x3F)));
      v.push_back(static_cast<char>(0x80 | (variant & 0x3F)));
    }
    storage->push_back(std::move(v));
    storage->push_back(std::string(1, canonical));
    pairs.push_back({storage->at(storage->size() - 2).c_str(),
                     storage->at(storage->size() - 1).c_str()});
  };
  for (char c = 0x21; c <= 0x7E; ++c) {
    add(0xFF01 + (c - 0x21), c);
  }
  add(0x3000, ' ');
  return pairs;
}

// Half-width katakana (one character each) and their canonical form.
constexpr char kHalfKana[] =
    "｡｢｣､･ｦｧｨｩｪｫｬｭｮｯｰｱｲｳｴｵｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓﾔﾕﾖﾗﾘﾙﾚﾛﾜﾝ";
constexpr char kFullKana[] =
    "。「」、・ヲァィゥェォャュョッーアイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレロワン";

// Voiced and semi-voiced pairs (two half-width characters, one canonical).
constexpr char kVoicedBase[] = "ｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾊﾋﾌﾍﾎ";
constexpr char kVoicedFull[] = "ガギグゲゴザジズゼゾダヂヅデドバビブベボ";
constexpr char kSemiBase[] = "ﾊﾋﾌﾍﾎ";
constexpr char kSemiFull[] = "パピプペポ";

size_t CodePoints(const std::string& s) {
  size_t n = 0;
  for (unsigned char c : s) {
    if ((c & 0xC0) != 0x80) ++n;
  }
  return n;
}

// The static part: Zen's side cannot be given a raw string. This one is
// checked at compile time, so it is not disabled.
static_assert(!std::is_constructible_v<CanonicalText, std::string>,
              "a CanonicalText must come from the layer, not from a string");
static_assert(!std::is_convertible_v<std::string, CanonicalText>,
              "a CanonicalText must come from the layer, not from a string");

TEST(FormLayerTest, RoundTripOverTheAsciiPairs) {
  for (const Pair& pair : AsciiPairs()) {
    for (const char* ime : {pair.variant, pair.canonical}) {
      const Folded folded = Canonicalize(ime);
      EXPECT_EQ(folded.text.str(), pair.canonical) << ime;
      EXPECT_EQ(Render(folded.text, folded.forms), ime);
      EXPECT_EQ(folded.forms.empty(), ime == pair.canonical) << ime;
    }
  }
}

TEST(FormLayerTest, RoundTripOverTheKatakanaPairs) {
  const std::string half = kHalfKana;
  const std::string full = kFullKana;
  ASSERT_EQ(CodePoints(half), CodePoints(full));
  const Folded folded = Canonicalize(half);
  EXPECT_EQ(folded.text.str(), full);
  EXPECT_EQ(Render(folded.text, folded.forms), half);
  ASSERT_EQ(folded.forms.runs().size(), 1u);
  EXPECT_EQ(folded.forms.runs()[0].begin, 0u);
  EXPECT_EQ(folded.forms.runs()[0].end, CodePoints(full));
}

TEST(FormLayerTest, VoicedAndSemiVoicedPairsAreOneCanonicalCharacter) {
  const std::string base = kVoicedBase;
  const std::string full = kVoicedFull;
  ASSERT_EQ(CodePoints(base) , CodePoints(full));
  // Walk the characters of the lists in step.
  size_t bi = 0, fi = 0;
  while (bi < base.size()) {
    const std::string half_char = base.substr(bi, 3);
    const std::string full_char = full.substr(fi, 3);
    const std::string ime = half_char + "ﾞ";
    const Folded folded = Canonicalize(ime);
    EXPECT_EQ(folded.text.str(), full_char) << ime;
    EXPECT_EQ(CodePoints(folded.text.str()), 1u) << ime;
    EXPECT_EQ(Render(folded.text, folded.forms), ime);
    bi += 3;
    fi += 3;
  }
  const std::string semi = kSemiBase;
  const std::string semi_full = kSemiFull;
  for (size_t i = 0; i < semi.size(); i += 3) {
    const std::string ime = semi.substr(i, 3) + "ﾟ";
    const Folded folded = Canonicalize(ime);
    EXPECT_EQ(folded.text.str(), semi_full.substr(i, 3)) << ime;
    EXPECT_EQ(Render(folded.text, folded.forms), ime);
  }
  // ｳﾞ is ヴ, and a mark that pairs with nothing stays a character of its own
  // and still round-trips.
  EXPECT_EQ(Canonicalize("ｳﾞ").text.str(), "ヴ");
  for (const char* ime : {"ｱﾞ", "ｱﾟ", "ﾞ", "ﾟ", "ｶﾟ"}) {
    const Folded folded = Canonicalize(ime);
    EXPECT_EQ(Render(folded.text, folded.forms), ime);
  }
  // ヴ (canonical) and ｳﾞ (variant) differ only in the form record.
  EXPECT_TRUE(Canonicalize("ヴ").forms.empty());
  EXPECT_FALSE(Canonicalize("ｳﾞ").forms.empty());
}

TEST(FormLayerTest, ContentIsNotFolded) {
  for (const char* content :
       {"・", "/", "〜", "~", "、", ",", "。", ".", "「」", "[]", "ひらがな",
        "カタカナ", "漢字", "￥", "￠", "゛゜"}) {
    const Folded folded = Canonicalize(content);
    EXPECT_EQ(folded.text.str(), content) << content;
    EXPECT_TRUE(folded.forms.empty()) << content;
  }
  // The variants of the folded punctuation do fold onto the content character
  // of their own width pair, never onto the other one.
  EXPECT_EQ(Canonicalize("･").text.str(), "・");
  EXPECT_FALSE(Canonicalize("･").forms.empty());
  EXPECT_EQ(Canonicalize("～").text.str(), "~");
  EXPECT_EQ(Canonicalize("〜").text.str(), "〜");
  EXPECT_EQ(Canonicalize("．").text.str(), ".");
  EXPECT_EQ(Canonicalize("｡").text.str(), "。");
}

TEST(FormLayerTest, RoundTripOfRandomMixes) {
  const std::vector<std::string> pieces = {
      "A", "ａ", "Z", "Ｚ", "0", "０", "9", "９", "!", "！", "?", "？", "(",
      "（", ")", "）", "~", "～", "\\", "＼", " ", "　", "ｶﾞ", "ガ", "ﾋﾟ",
      "ピ", "ｳﾞ", "ヴ", "ｱ", "ア", "ｰ", "ー", "ﾞ", "ﾟ", "｡", "。", "･", "・",
      "/", "〜", "ひ", "ら", "漢", "字", "人", "で", "円", ".", "．", ",",
      "，", "、", "「", "｢", "」", "｣"};
  std::mt19937 rng(20261208);
  for (int i = 0; i < 3000; ++i) {
    std::string ime;
    const int length = 1 + static_cast<int>(rng() % 20);
    for (int j = 0; j < length; ++j) ime += pieces[rng() % pieces.size()];
    const Folded folded = Canonicalize(ime);
    ASSERT_EQ(Render(folded.text, folded.forms), ime) << ime;
    // Idempotent: reading the rendering again gives the same pair.
    const Folded again = Canonicalize(Render(folded.text, folded.forms));
    EXPECT_EQ(again.text, folded.text) << ime;
    EXPECT_EQ(again.forms, folded.forms) << ime;
    // The positions cover the string and are monotone.
    EXPECT_EQ(folded.positions.ime_size(), CodePoints(ime)) << ime;
    EXPECT_EQ(folded.positions.canonical_size(), CodePoints(folded.text.str()))
        << ime;
    size_t last = 0;
    for (size_t c = 0; c <= folded.positions.canonical_size(); ++c) {
      const size_t at = folded.positions.ToIme(c);
      EXPECT_GE(at, last) << ime;
      last = at;
    }
    EXPECT_EQ(folded.positions.ToIme(folded.positions.canonical_size()),
              CodePoints(ime));
  }
}

TEST(FormLayerTest, FromStoredRefusesVariantCharacters) {
  EXPECT_TRUE(CanonicalText::FromStored("ABC・ガ漢字").has_value());
  EXPECT_FALSE(CanonicalText::FromStored("ＡＢＣ").has_value());
  EXPECT_FALSE(CanonicalText::FromStored("ｺﾝﾋﾟｭｰﾀ").has_value());
  EXPECT_FALSE(CanonicalText::FromStored("　").has_value());
}

TEST(FormLayerTest, PositionMapOfAHalfWidthKanaString) {
  // ｺ0 ﾝ1 ﾋ2 ﾟ3 ｭ4 ｰ5 ﾀ6  ->  コ0 ン1 ピ2 ュ3 ー4 タ5
  const Folded folded = Canonicalize("ｺﾝﾋﾟｭｰﾀ");
  EXPECT_EQ(folded.text.str(), "コンピュータ");
  const PositionMap& map = folded.positions;
  EXPECT_EQ(map.ime_size(), 7u);
  EXPECT_EQ(map.canonical_size(), 6u);
  EXPECT_EQ(map.ToCanonical(0).pos, 0u);
  EXPECT_EQ(map.ToCanonical(2).pos, 2u);
  EXPECT_FALSE(map.ToCanonical(2).inside);
  // Between ﾋ and ﾟ: inside one canonical character, not a place to cut.
  EXPECT_EQ(map.ToCanonical(3).pos, 2u);
  EXPECT_TRUE(map.ToCanonical(3).inside);
  EXPECT_EQ(map.ToCanonical(4).pos, 3u);
  EXPECT_FALSE(map.ToCanonical(4).inside);
  EXPECT_EQ(map.ToCanonical(7).pos, 6u);
  EXPECT_EQ(map.ToIme(2), 2u);
  EXPECT_EQ(map.ToIme(3), 4u);
  EXPECT_EQ(map.ToIme(6), 7u);
  // The F8 mid-word cut of the KANAFIX report: cut after ピ (canonical 3) is
  // after ﾋﾟ in the IME string, so the mark never moves to the next block.
  const size_t cut = map.ToIme(3);
  const std::string ime = "ｺﾝﾋﾟｭｰﾀ";
  std::string head;
  size_t seen = 0;
  for (size_t i = 0; i < ime.size() && seen < cut;) {
    size_t len = 1;
    while (i + len < ime.size() &&
           (static_cast<unsigned char>(ime[i + len]) & 0xC0) == 0x80) {
      ++len;
    }
    head += ime.substr(i, len);
    i += len;
    ++seen;
  }
  EXPECT_EQ(head, "ｺﾝﾋﾟ");
}

TEST(FormLayerTest, PositionMapOfOneToOneStrings) {
  const Folded folded = Canonicalize("ＡＢＣあ");
  EXPECT_EQ(folded.positions.canonical_size(), 4u);
  for (size_t i = 0; i <= 4; ++i) {
    EXPECT_EQ(folded.positions.ToIme(i), i);
    EXPECT_EQ(folded.positions.ToCanonical(i).pos, i);
    EXPECT_FALSE(folded.positions.ToCanonical(i).inside);
  }
}

TEST(FormLayerTest, SpliceKeepsTheFormInsideARun) {
  const Folded folded = Canonicalize("ＡＢＣ");
  ASSERT_EQ(folded.text.str(), "ABC");
  ASSERT_EQ(folded.forms.runs().size(), 1u);
  // Zen writes X for B: same length, inside the run.
  const FormRecord same = folded.forms.Splice(1, 2, 1);
  EXPECT_EQ(same, folded.forms);
  EXPECT_EQ(Render(Canonicalize("AXC").text, same), "ＡＸＣ");
  // It writes two characters for B: the run grows.
  const FormRecord grown = folded.forms.Splice(1, 2, 2);
  ASSERT_EQ(grown.runs().size(), 1u);
  EXPECT_EQ(grown.runs()[0].end, 4u);
}

TEST(FormLayerTest, SpliceAcrossABoundaryClears) {
  const Folded folded = Canonicalize("Ａ" "B");
  ASSERT_EQ(folded.forms.runs().size(), 1u);  // [0, 1)
  // The replaced range spans the end of the run: the new text is not a
  // variant (the rules decide its form later).
  const FormRecord spans = folded.forms.Splice(0, 2, 2);
  EXPECT_TRUE(spans.empty());
  // A range after the run only moves what follows.
  const Folded two = Canonicalize("AＢＣ");
  const FormRecord after = two.forms.Splice(0, 1, 3);
  ASSERT_EQ(after.runs().size(), 1u);
  EXPECT_EQ(after.runs()[0].begin, 3u);
  EXPECT_EQ(after.runs()[0].end, 5u);
}

TEST(FormLayerTest, SliceMovesTheRunsToZero) {
  const Folded folded = Canonicalize("aＢＣd");
  const FormRecord part = folded.forms.Slice(1, 3);
  ASSERT_EQ(part.runs().size(), 1u);
  EXPECT_EQ(part.runs()[0].begin, 0u);
  EXPECT_EQ(part.runs()[0].end, 2u);
}

TEST(FormLayerTest, RulesDecideTheForm) {
  const CanonicalText text = Canonicalize("3人で100円").text;
  FormRules rules;
  rules.Set(FormGroup::kDigit, {FormRule::kFull, FormRule::kHalf});
  const LastForms last;
  // Typed full-width, converted half-width.
  const FormRecord preedit =
      ResolveForms(text, Stage::kPreedit, rules, last, {});
  ASSERT_EQ(preedit.runs().size(), 2u);
  EXPECT_EQ(Render(text, preedit), "３人で１００円");
  EXPECT_TRUE(ResolveForms(text, Stage::kConversion, rules, last, {}).empty());
  // The groups never give a form to kanji or kana.
  EXPECT_FALSE(preedit.IsVariantAt(1));
  EXPECT_FALSE(preedit.IsVariantAt(2));
}

TEST(FormLayerTest, KatakanaIsCanonicalFullWidth) {
  const CanonicalText text = Canonicalize("コンピュータ").text;
  FormRules rules;
  const LastForms last;
  rules.Set(FormGroup::kKatakana, {FormRule::kFull, FormRule::kFull});
  EXPECT_TRUE(ResolveForms(text, Stage::kConversion, rules, last, {}).empty());
  rules.Set(FormGroup::kKatakana, {FormRule::kFull, FormRule::kHalf});
  const FormRecord half =
      ResolveForms(text, Stage::kConversion, rules, last, {});
  EXPECT_EQ(Render(text, half), "ｺﾝﾋﾟｭｰﾀ");
}

TEST(FormLayerTest, LastFormIsTheLastWidthOfTheGroup) {
  const CanonicalText text = Canonicalize("agi100").text;
  FormRules rules;
  rules.Set(FormGroup::kAlphabet, {FormRule::kLast, FormRule::kLast});
  rules.Set(FormGroup::kDigit, {FormRule::kHalf, FormRule::kHalf});
  LastForms last;
  last.Set(FormGroup::kAlphabet, Width::kFull);
  EXPECT_EQ(Render(text, ResolveForms(text, Stage::kConversion, rules, last,
                                      {})),
            "ａｇｉ100");
  last.Set(FormGroup::kAlphabet, Width::kHalf);
  EXPECT_EQ(Render(text, ResolveForms(text, Stage::kConversion, rules, last,
                                      {})),
            "agi100");
}

TEST(FormLayerTest, AnExplicitChoiceWinsInsideItsWindowOnly) {
  const CanonicalText text = Canonicalize("3人で100円").text;
  FormRules rules;
  rules.Set(FormGroup::kDigit, {FormRule::kHalf, FormRule::kHalf});
  const LastForms last;
  // The user chose a full-width 3 (window [0, 1)): 100 follows the setting.
  ExplicitForm full_three;
  full_three.begin = 0;
  full_three.end = 1;
  full_three.forms = FormRecord::FromRuns({{0, 1}});
  const FormRecord resolved = ResolveForms(
      text, Stage::kConversion, rules, last, absl::MakeConstSpan(&full_three, 1));
  EXPECT_EQ(Render(text, resolved), "３人で100円");

  // The setting says full-width digits; the user chose a half-width 3.
  rules.Set(FormGroup::kDigit, {FormRule::kFull, FormRule::kFull});
  ExplicitForm half_three;
  half_three.begin = 0;
  half_three.end = 1;  // no runs: the canonical (half-width) form
  const FormRecord resolved2 = ResolveForms(
      text, Stage::kConversion, rules, last, absl::MakeConstSpan(&half_three, 1));
  EXPECT_EQ(Render(text, resolved2), "3人で１００円");
}

TEST(FormLayerTest, AFormOnACharacterWithoutAGroupIsDropped) {
  const CanonicalText text = Canonicalize("漢字ab").text;
  ExplicitForm all;
  all.begin = 0;
  all.end = 4;
  all.forms = FormRecord::FromRuns({{0, 4}});
  const FormRules rules;
  const LastForms last;
  const FormRecord resolved = ResolveForms(
      text, Stage::kConversion, rules, last, absl::MakeConstSpan(&all, 1));
  EXPECT_FALSE(resolved.IsVariantAt(0));
  EXPECT_FALSE(resolved.IsVariantAt(1));
  EXPECT_TRUE(resolved.IsVariantAt(2));
  EXPECT_TRUE(resolved.IsVariantAt(3));
}

TEST(FormLayerTest, F8IsTheFormOfTheKatakanaResult) {
  // F8 on a block is F7's text with the variant form on its katakana: a cut
  // inside a chunk (ぴ|ゅ) cannot lose a semi-voiced mark.
  const CanonicalText f7 = Canonicalize("コンピュータ").text;
  const FormRecord half = FormRecord::FromRuns({{0, 6}});
  EXPECT_EQ(Render(f7, half), "ｺﾝﾋﾟｭｰﾀ");
  EXPECT_EQ(Render(Canonicalize("コンピ").text, half.Slice(0, 3)), "ｺﾝﾋﾟ");
}

TEST(FormLayerTest, VariantFormsOfTheKatakanaGroups) {
  const CanonicalText text = Canonicalize("コンピュータ、Aの").text;
  const FormRecord record =
      VariantFormsOf(text, {FormGroup::kKatakana, FormGroup::kJapanesePunct});
  EXPECT_EQ(Render(text, record), "ｺﾝﾋﾟｭｰﾀ､Aの");
}

// The Space list (form_layer.md Q3): the layer builds both widths of a
// candidate; the primary is the one the settings give, the other the
// alternative.
TEST(FormLayerTest, AlternativesOfTheSpaceList) {
  const LastForms last;
  FormRules rules;  // everything full-width
  auto of = [&](const char* text) {
    return Alternatives(Canonicalize(text).text, rules, last);
  };
  EXPECT_FALSE(of("漢字かな").has_value());
  auto digits = of("3人で100円");
  ASSERT_TRUE(digits.has_value());
  EXPECT_EQ(digits->primary, "３人で１００円");
  EXPECT_EQ(digits->secondary, "3人で100円");
  auto kana = of("コンピュータ");
  ASSERT_TRUE(kana.has_value());
  EXPECT_EQ(kana->primary, "コンピュータ");
  EXPECT_EQ(kana->secondary, "ｺﾝﾋﾟｭｰﾀ");
  rules.Set(FormGroup::kDigit, {FormRule::kHalf, FormRule::kHalf});
  digits = of("3人で100円");
  EXPECT_EQ(digits->primary, "3人で100円");
  EXPECT_EQ(digits->secondary, "３人で１００円");
  rules.Set(FormGroup::kDigit, {FormRule::kLast, FormRule::kLast});
  digits = of("3人で100円");  // last form of the digits: half-width at first
  EXPECT_EQ(digits->primary, "3人で100円");
  EXPECT_EQ(digits->secondary, "３人で１００円");
  // The text given in a variant form is the same text.
  EXPECT_EQ(of("３人で１００円")->primary, of("3人で100円")->primary);
}

}  // namespace
}  // namespace mozc::zen::form
