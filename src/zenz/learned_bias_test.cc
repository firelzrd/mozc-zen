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

#include "zenz/learned_bias.h"
#include "zenz/learning_policy.h"

#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "testing/gunit.h"

namespace mozc::zenz {
namespace {

using Strings = std::vector<std::string>;

LearnedEntry Entry(std::string reading, std::string surface, LearnedKind kind,
                   std::vector<LearnedContext> contexts = {},
                   std::string original = "") {
  // A correction: of `original`, triggered; without one, of something
  // else, not triggered (user dictionary words: Word).
  LearnedEntry e;
  e.reading = std::move(reading);
  e.triggered = !original.empty();
  e.original = original.empty() ? "誤" : std::move(original);
  e.surface = std::move(surface);
  e.kind = kind;
  e.contexts = std::move(contexts);
  return e;
}

LearnedContext Context(std::string left, std::string right = "",
                       std::string left2 = "") {
  return {std::move(left), std::move(left2), std::move(right)};
}

// A learned name (a correction of what zenz wrote, not triggered): the full
// bonus (3) in any context, wherever its reading is.
LearnedEntry Name(std::string reading, std::string surface) {
  return Entry(std::move(reading), std::move(surface), LearnedKind::kName);
}

// A user dictionary word (no original): only at Mozc's segments.
LearnedEntry Word(std::string reading, std::string surface) {
  LearnedEntry e = Entry(std::move(reading), std::move(surface),
                         LearnedKind::kDictionary);
  e.original.clear();
  return e;
}

// A user dictionary word of high priority (§7.5): forced.
LearnedEntry ForcedWord(std::string reading, std::string surface) {
  LearnedEntry e = Word(std::move(reading), std::move(surface));
  e.forced = true;
  return e;
}

std::shared_ptr<const LearnedBias> Bias(std::vector<LearnedEntry> entries) {
  return std::make_shared<const LearnedBias>(std::move(entries));
}

// "rest:bonus" of each target, the bonus in hundredths, where the model's
// most probable token is `top`.
Strings Targets(const LearnedBias::Tracker& t, absl::string_view top = "") {
  Strings out;
  for (const LearnedBias::Target& target : t.Targets(top)) {
    out.push_back(std::string(target.rest) + ":" +
                  std::to_string(std::lround(target.bonus * 100)));
  }
  return out;
}

// The context tree (zenz_learning.md section 10): a context carries the bag
// of words of the sentence it was made in.
constexpr char kFarCommon[] = "はきのうのまえにみたあのおもしろい";

LearnedContext FarContext(const std::string& sentence_reading) {
  // The right context of what follows ほんこん: 12 characters, the same for
  // both sentences; the words beyond it tell them apart.
  LearnedContext c = Context("", std::string(kFarCommon).substr(0, 36));
  c.words = ReadingGrams(sentence_reading, "ほんこん", 128);
  return c;
}

std::string Surfaces(const Strings& targets) {
  std::string out;
  for (const std::string& t : targets) {
    out += t.substr(0, t.rfind(':')) + "|";
  }
  return out;
}

// ホンコン -> 香港 and 香港 -> ホンコン were made in the same left and right
// context (the first 12 characters after the reading are the same), one in
// a sentence about 芸人, the other about 街: only the words beyond tell. Each
// applies where the input has the words of its sentence.
TEST(LearnedBiasTest, WordsBeyondTheRightContextDecideBetweenRivalEntries) {
  const std::string geininn = std::string("ほんこん") + kFarCommon + "げいにん";
  const std::string machi = std::string("ほんこん") + kFarCommon + "まち";
  const std::shared_ptr<const LearnedBias> bias = Bias(
      {Entry("ほんこん", "ホンコン", LearnedKind::kOrthographic,
             {FarContext(geininn)}, "香港"),
       Entry("ほんこん", "香港", LearnedKind::kOrthographic,
             {FarContext(machi)}, "ホンコン")});
  EXPECT_EQ(Surfaces(Targets(LearnedBias::Tracker(bias, geininn), "香")),
            "ホンコン|");
  EXPECT_EQ(Surfaces(Targets(LearnedBias::Tracker(bias, machi), "ホ")),
            "香港|");
}

// A correction made in one sentence applies to another that has the same
// content word (the correction is a concept, not a sentence) where the
// output was committed as something else in a sentence of other words (a
// loss there): the words tell the two contexts apart, one shared word is
// enough, and the sentence the input is like decides.
TEST(LearnedBiasTest, WordsTellAContextFromOneThatSaysOtherwise) {
  const std::string geininn = std::string("ほんこん") + kFarCommon + "げいにん";
  const std::string machi = std::string("ほんこん") + kFarCommon + "まち";
  LearnedContext won = FarContext(geininn);
  LearnedContext lost = FarContext(machi);
  lost.count = 0;
  lost.losses = 1;
  const std::shared_ptr<const LearnedBias> bias = Bias(
      {Entry("ほんこん", "ホンコン", LearnedKind::kOrthographic, {won, lost},
             "香港")});
  // The very sentences.
  EXPECT_EQ(Surfaces(Targets(LearnedBias::Tracker(bias, geininn), "香")),
            "ホンコン|");
  EXPECT_TRUE(Targets(LearnedBias::Tracker(bias, machi), "香").empty());
  // Other sentences: the content word of the first sentence is in one (and
  // none of the other's).
  EXPECT_EQ(Surfaces(Targets(
                LearnedBias::Tracker(bias, "ほんこんはあさからのげいにん"),
                "香")),
            "ホンコン|");
  EXPECT_EQ(Surfaces(Targets(
                LearnedBias::Tracker(bias, "ほんこんはげいにんのような"),
                "香")),
            "ホンコン|");
  EXPECT_TRUE(Targets(LearnedBias::Tracker(bias, "ほんこんはあさからのまち"),
                      "香")
                  .empty());
}

// With nothing to tell the context from (a correction that only won), a
// word or two in common is chance, not a match: a homophone's context made
// of words alone needs kMinSharedWords of them (1,229 sentences measured:
// zenz_learning.md section 10.9).
TEST(LearnedBiasTest, AFewWordsInCommonAreNotAMatchWithoutARival) {
  const std::string geininn = std::string("ほんこん") + kFarCommon + "げいにん";
  LearnedContext won = FarContext(geininn);
  won.right.clear();  // only its words could match
  const std::shared_ptr<const LearnedBias> bias = Bias(
      {Entry("ほんこん", "ホンコン", LearnedKind::kHomophone, {won},
             "香港")});
  // One word in common (げいにん): not enough.
  EXPECT_TRUE(Targets(LearnedBias::Tracker(bias, "ほんこんはあさからのげいにん"),
                      "香")
                  .empty());
  // The whole sentence, or a long stretch of it: enough.
  EXPECT_FALSE(
      Targets(LearnedBias::Tracker(bias, geininn), "香").empty());
  EXPECT_FALSE(
      Targets(LearnedBias::Tracker(
                  bias, std::string("ほんこんはあさに") + kFarCommon +
                            "げいにん"),
              "香")
          .empty());
}

// An entry that holds in any context anyway (an orthographic variant) uses
// the gap of its context for a single word in common: a chance match costs
// it nothing.
TEST(LearnedBiasTest, AnOrthographicVariantMatchesByOneSharedWord) {
  const std::string geininn = std::string("ほんこん") + kFarCommon + "げいにん";
  LearnedContext won = FarContext(geininn);
  won.right.clear();
  won.gap = 4.0;
  won.gap_model = 1;
  const std::shared_ptr<const LearnedBias> bias = Bias(
      {Entry("ほんこん", "ホンコン", LearnedKind::kOrthographic, {won},
             "香港")});
  const Strings one =
      Targets(LearnedBias::Tracker(bias, "ほんこんはあさからのげいにん"), "香");
  const Strings none =
      Targets(LearnedBias::Tracker(bias, "ほんこんはあさからのまち"), "香");
  ASSERT_EQ(one.size(), 1);
  ASSERT_EQ(none.size(), 1);
  EXPECT_NE(one[0], none[0]);
}

TEST(StrengthPolicyTest, Table) {
  const LearnedKind kName = LearnedKind::kName;
  const LearnedKind kDictionary = LearnedKind::kDictionary;
  const LearnedKind kOrthographic = LearnedKind::kOrthographic;
  const LearnedKind kHomophone = LearnedKind::kHomophone;
  const ContextMatch none;
  const ContextMatch left{.left = true};
  const ContextMatch left2{.left = true, .left2 = true};
  const ContextMatch right{.right = true};
  const ContextMatch both{.left = true, .right = true};
  struct Case {
    const char* name;
    LearnedEntry entry;
    std::vector<ContextMatch> matches;
    double bonus;
  };
  const Case cases[] = {
      // bonus 3 x max(the kind's weight without a match, the best match's)
      {"name, no context", Entry("", "", kName), {}, 3.0},
      {"dictionary, no context", Entry("", "", kDictionary), {}, 3.0},
      {"orthographic, none matches",
       Entry("", "", kOrthographic, {Context("a")}), {none}, 3.0},
      {"homophone, none matches",
       Entry("", "", kHomophone, {Context("a", "があれば")}), {none}, 0.0},
      {"homophone, left", Entry("", "", kHomophone, {Context("a")}), {left},
       3 * 1.0},
      {"homophone, left and right",
       Entry("", "", kHomophone, {Context("a", "があれば")}), {both},
       3 * 1.33},
      {"homophone, two to the left",
       Entry("", "", kHomophone, {Context("a", "", "b")}), {left2}, 3 * 1.33},
      {"homophone, right only",
       Entry("", "", kHomophone, {Context("a", "があれば")}), {right},
       3 * 0.67},
      {"right only on function words does not count",
       Entry("", "", kHomophone, {Context("a", "する")}), {right}, 0.0},
      {"left and right on function words: left",
       Entry("", "", kHomophone, {Context("a", "をする")}), {both}, 3 * 1.0},
      {"name, right only: never weaker than no match",
       Entry("", "", kName, {Context("a", "さんに")}), {right}, 3 * 1.0},
      {"name, left and right",
       Entry("", "", kName, {Context("a", "さんに")}), {both}, 3 * 1.33},
      {"the best of the contexts",
       Entry("", "", kHomophone, {Context("a", "があれば"), Context("b")}),
       {right, left}, 3 * 1.0},
      {"homophone after two left contexts: promoted",
       Entry("", "", kHomophone, {Context("a"), Context("b")}), {none, none},
       3 * 0.33 * learning_policy::Support({2, 0})},
      {"promoted, a right-only match weighs more",
       Entry("", "", kHomophone,
             {Context("a", "があれば"), Context("b")}),
       {right, none}, 3 * 0.67},
      {"the same left twice: not promoted",
       Entry("", "", kHomophone, {Context("a", "は"), Context("a", "が")}),
       {none, none}, 0.0},
      {"empty lefts: not promoted",
       Entry("", "", kHomophone, {Context("", "は"), Context("", "が")}),
       {none, none}, 0.0},
      {"promoted, a left match weighs more",
       Entry("", "", kHomophone, {Context("a"), Context("b")}), {none, left},
       3.0},
  };
  for (const Case& c : cases) {
    EXPECT_NEAR(StrengthPolicy(c.entry, c.matches), c.bonus, 1e-9) << c.name;
  }
}

TEST(StrengthPolicyTest, ARepeatedCorrectionStrengthensWithDiminishingReturns) {
  // The least bonus times the support of n wins (learning_policy.h):
  // 1 -> 3, 10 -> about 8.3; monotonic in n.
  const ContextMatch left{.left = true};
  double last = 0.0;
  for (uint32_t n = 1; n <= 10; ++n) {
    LearnedEntry entry =
        Entry("", "", LearnedKind::kHomophone, {Context("a")});
    entry.contexts[0].count = n;
    const double bonus = StrengthPolicy(entry, {left});
    EXPECT_NEAR(bonus, 3.0 * learning_policy::Support({n, 0}), 1e-9) << n;
    EXPECT_GT(bonus, last) << n;
    last = bonus;
  }
  EXPECT_NEAR(last, 3.0 * learning_policy::MaxSupport(), 1e-9);

  // The count of the context that matches counts: not another's.
  LearnedEntry entry = Entry("", "", LearnedKind::kHomophone,
                             {Context("a"), Context("b")});
  entry.contexts[0].count = 1;
  entry.contexts[1].count = 10;
  EXPECT_NEAR(StrengthPolicy(entry, {left, ContextMatch()}), 3.0, 1e-9);
  // Where no context matches but the entry holds anywhere (a name), the
  // most any of them has.
  LearnedEntry name = Entry("", "", LearnedKind::kName, {Context("a")});
  name.contexts[0].count = 10;
  EXPECT_NEAR(StrengthPolicy(name, {ContextMatch()}),
              3.0 * learning_policy::MaxSupport(), 1e-9);
}

// The bonus is what the gap measured takes: the gap and a margin of 0.5,
// never less than the least bonus, the gap counted at most 8.
TEST(StrengthPolicyTest, TheGapMeasuredSizesTheBonus) {
  constexpr uint64_t kModel = 7;
  const ContextMatch left{.left = true};
  const ContextMatch right{.right = true};
  auto entry = [&](double gap, uint64_t model, uint32_t count = 1) {
    LearnedEntry e = Entry("", "", LearnedKind::kHomophone, {Context("a")});
    e.contexts[0].gap = gap;
    e.contexts[0].gap_model = model;
    e.contexts[0].count = count;
    return e;
  };
  // A gap past the least bonus: the gap and the margin.
  EXPECT_NEAR(StrengthPolicy(entry(5.0, kModel), {left}, kModel), 5.5, 1e-9);
  // A small one: the least bonus holds.
  EXPECT_NEAR(StrengthPolicy(entry(1.0, kModel), {left}, kModel), 3.0, 1e-9);
  EXPECT_NEAR(StrengthPolicy(entry(0.0, kModel), {left}, kModel), 3.0, 1e-9);
  // A huge one: counted at most 8.
  EXPECT_NEAR(StrengthPolicy(entry(20.0, kModel), {left}, kModel), 8.5, 1e-9);
  // Another model measured it, or the decoding one is not known: the least.
  EXPECT_NEAR(StrengthPolicy(entry(5.0, kModel), {left}, kModel + 1), 3.0,
              1e-9);
  EXPECT_NEAR(StrengthPolicy(entry(5.0, kModel), {left}, 0), 3.0, 1e-9);
  EXPECT_NEAR(StrengthPolicy(entry(5.0, 0), {left}, kModel), 3.0, 1e-9);
  // A repetition multiplies it by the support of n wins.
  EXPECT_NEAR(StrengthPolicy(entry(5.0, kModel, 3), {left}, kModel),
              5.5 * learning_policy::Support({3, 0}), 1e-9);
  // The weight of the match does not lessen it (the gap was measured where
  // the correction was made): a right context alone, 0.67 of the least.
  EXPECT_NEAR(StrengthPolicy(entry(5.0, kModel), {right}, kModel), 5.5, 1e-9);
  EXPECT_NEAR(StrengthPolicy(entry(1.0, kModel), {right}, kModel), 3.0 * 0.67,
              1e-9);
  // Where no context matches, the gap is of another context: not used.
  LearnedEntry name = Entry("", "", LearnedKind::kName, {Context("a")});
  name.contexts[0].gap = 6.0;
  name.contexts[0].gap_model = kModel;
  EXPECT_NEAR(StrengthPolicy(name, {ContextMatch()}, kModel), 3.0, 1e-9);
  // The gap of the context that matches best counts.
  LearnedEntry two = Entry("", "", LearnedKind::kHomophone,
                           {Context("a"), Context("b")});
  two.contexts[0].gap = 2.0;
  two.contexts[0].gap_model = kModel;
  two.contexts[1].gap = 6.0;
  two.contexts[1].gap_model = kModel;
  EXPECT_NEAR(StrengthPolicy(two, {left, ContextMatch()}, kModel), 3.0, 1e-9);
  EXPECT_NEAR(StrengthPolicy(two, {ContextMatch(), left}, kModel), 6.5, 1e-9);
}

TEST(StrengthPolicyTest, FunctionWords) {
  const struct {
    const char* reading;
    bool only;
  } cases[] = {
      {"する", true},     {"をする", true},  {"ではない", true},
      {"は", true},       {"です", true},    {"に", true},
      {"があれば", false}, {"さんに", false}, {"なとけい", false},
      {"をみる", false},  {"", false},
  };
  for (const auto& c : cases) {
    EXPECT_EQ(IsFunctionWordsOnly(c.reading), c.only) << c.reading;
  }
}

TEST(LearnedBiasTest, StartsWhereTheReadingStartsAndFollowsTheSurface) {
  LearnedBias::Tracker t(Bias({Name("きかい", "機会")}), "いいきかい");
  EXPECT_EQ(Targets(t), Strings{});
  t.Append("い", "");
  t.Append("い", "");
  EXPECT_EQ(Targets(t), Strings{"機会:300"});
  t.Append("機", "");
  EXPECT_EQ(Targets(t), Strings{"会:300"});
  t.Append("会", "");
  EXPECT_EQ(Targets(t), Strings{});
}

TEST(LearnedBiasTest, TheKanaAfterASurfaceArePushedOnlyAfterANameOrAWord) {
  // After a name (歩), the kana of the reading (ちゃん) get the bonus, so a
  // kanji is not written after it (歩美ちゃん).
  LearnedBias::Tracker name(Bias({Name("あゆみ", "歩")}), "あゆみちゃん");
  name.Append("歩", "");
  EXPECT_EQ(Targets(name), Strings{"ちゃん:300"});
  // After a spelling (今 -> いま), not: the next word may well be a kanji
  // one (いま何時: いまなんじ was written).
  LearnedBias::Tracker spelling(
      Bias({Entry("いま", "いま", LearnedKind::kOrthographic, {}, "今")}),
      "いまなんじ");
  spelling.Append("い", "今");
  spelling.Append("ま", "");
  EXPECT_EQ(Targets(spelling), Strings{});
}

// Per character of the output so far: whether the bias wrote it.
std::vector<bool> LearnedChars(const LearnedBias::Tracker& t) {
  std::vector<bool> out;
  for (const AppliedRef& a : t.Applied()) out.push_back(a != nullptr);
  return out;
}

TEST(LearnedBiasTest, CharactersTheBiasWroteAreMarked) {
  LearnedBias::Tracker t(
      Bias({Entry("いま", "いま", LearnedKind::kOrthographic, {}, "今")}),
      "いまなんじ");
  t.Append("い", "今");  // the model's own choice was 今: the bias wrote い
  t.Append("ま", "");
  t.Append("何", "何");  // the model's own
  t.Append("時", "");
  EXPECT_EQ(LearnedChars(t), std::vector<bool>({true, true, false, false}));
  // The model's own choice, where it is what the entry says: not marked.
  LearnedBias::Tracker own(
      Bias({Entry("いま", "いま", LearnedKind::kOrthographic, {}, "今")}),
      "いま");
  own.Append("いま", "いま");
  EXPECT_EQ(LearnedChars(own), std::vector<bool>({false, false}));
}

TEST(LearnedBiasTest, TheCharactersCarryTheEntryAndTheContextThatWroteThem) {
  // The entry and the context its evidence was read from (the one that
  // matched: the left 今日の, not the one that did not).
  LearnedEntry entry = Entry("いま", "いま", LearnedKind::kOrthographic,
                             {Context("きょうの"), Context("ほかの")}, "今");
  LearnedBias::Tracker t(Bias({entry}), "いまなんじ", "きょうの");
  t.Append("い", "今");
  t.Append("ま", "");
  t.Append("何", "何");
  ASSERT_EQ(t.Applied().size(), 3u);
  ASSERT_NE(t.Applied()[0], nullptr);
  EXPECT_EQ(t.Applied()[0], t.Applied()[1]);  // one unit for the surface
  EXPECT_EQ(t.Applied()[0]->reading, "いま");
  EXPECT_EQ(t.Applied()[0]->original, "今");
  EXPECT_EQ(t.Applied()[0]->surface, "いま");
  EXPECT_EQ(t.Applied()[2], nullptr);
}

// ホンコン -> 香港 was made before はいいまち, and the output 香港 was
// committed as ホンコン before はいいげいにん (a loss there): the entry
// pushes in the first context, not in the second (the evidence of each
// context is its own).
TEST(LearnedBiasTest, ALossInAContextSwitchesTheEntryOffThereOnly) {
  LearnedContext machi = Context("", "はいいまち");
  LearnedContext geinin = Context("", "はいいげいにん");
  geinin.count = 0;
  geinin.losses = 1;
  const std::shared_ptr<const LearnedBias> bias = Bias(
      {Entry("ほんこん", "香港", LearnedKind::kOrthographic, {machi, geinin},
             "ホンコン")});
  const LearnedBias::Tracker in_machi(bias, "ほんこんはいいまち");
  EXPECT_EQ(Targets(in_machi, "ホ"), Strings({"香港:300"}));
  const LearnedBias::Tracker in_geinin(bias, "ほんこんはいいげいにん");
  EXPECT_TRUE(Targets(in_geinin, "ホ").empty());
  // As many wins as losses push nothing either; one more win pushes again.
  geinin.count = 1;
  const LearnedBias::Tracker even(
      Bias({Entry("ほんこん", "香港", LearnedKind::kOrthographic,
                  {machi, geinin}, "ホンコン")}),
      "ほんこんはいいげいにん");
  EXPECT_TRUE(Targets(even, "ホ").empty());
  geinin.count = 2;
  const LearnedBias::Tracker ahead(
      Bias({Entry("ほんこん", "香港", LearnedKind::kOrthographic,
                  {machi, geinin}, "ホンコン")}),
      "ほんこんはいいげいにん");
  EXPECT_FALSE(Targets(ahead, "ホ").empty());
}

// A correction made on the bare reading (no left and no right: the whole
// text) is of that very situation: it applies there, with its gap, and not
// to the same reading inside a longer text (a homophone's choice is of the
// context; a bare one has none to carry over).
TEST(LearnedBiasTest, ABareCorrectionAppliesToTheBareReadingWithItsGap) {
  constexpr uint64_t kModel = 77;
  LearnedContext bare = Context("", "");
  bare.right_end = true;
  bare.gap = 6.0;
  bare.gap_model = kModel;
  const std::shared_ptr<const LearnedBias> bias = Bias(
      {Entry("きしゃ", "帰社", LearnedKind::kHomophone, {bare}, "記者")});
  const LearnedBias::Tracker alone(bias, "きしゃ", "", {}, kModel);
  EXPECT_EQ(Targets(alone, "記"), Strings({"帰社:650"}));
  const LearnedBias::Tracker longer(bias, "きしゃがくる", "", {}, kModel);
  EXPECT_TRUE(Targets(longer, "記").empty());
  const LearnedBias::Tracker after(bias, "きしゃ", "今日の", {}, kModel);
  EXPECT_TRUE(Targets(after, "記").empty());
  // An orthographic one: the gap measured on the bare reading is used there.
  const std::shared_ptr<const LearnedBias> ortho = Bias(
      {Entry("あぎ", "agi", LearnedKind::kOrthographic, {bare}, "あぎ")});
  const LearnedBias::Tracker agi(ortho, "あぎ", "", {}, kModel);
  EXPECT_EQ(Targets(agi, "あ"), Strings({"agi:650"}));
}

// あず -> アズ was learned before にゃんぺろぺろ and the output アズ was
// committed as あず there (a loss): where no context matches, the entry has
// as many losses as wins and pushes nothing (the model decides: あずにゃん).
TEST(LearnedBiasTest, AnEntryThatLostAsOftenAsItWonPushesNowhere) {
  LearnedContext context = Context("", "にゃんぺろぺろ");
  context.losses = 1;
  const std::shared_ptr<const LearnedBias> bias = Bias(
      {Entry("あず", "アズ", LearnedKind::kOrthographic, {context}, "あず")});
  const LearnedBias::Tracker elsewhere(bias, "あずにゃんは");
  EXPECT_TRUE(Targets(elsewhere, "あ").empty());
  const LearnedBias::Tracker there(bias, "あずにゃんぺろぺろ");
  EXPECT_TRUE(Targets(there, "あ").empty());
  // Never lost: it holds anywhere, as before.
  context.losses = 0;
  const LearnedBias::Tracker kept(
      Bias({Entry("あず", "アズ", LearnedKind::kOrthographic, {context},
                  "あず")}),
      "あずにゃんは");
  EXPECT_FALSE(Targets(kept, "あ").empty());
}

TEST(LearnedBiasTest, ACharacterTheBiasChangedFurtherInIsMarkedToo) {
  // かな漢字 learned for かなかんじ: the model writes かな itself, goes on
  // with 感 and the bias writes 漢 (a character of it the model would not
  // have written), then 字 is the model's own again. The span's confidence
  // is not the model's to judge (§6) wherever the bias made a difference,
  // not only where it started the surface.
  LearnedBias::Tracker t(
      Bias({Entry("かなかんじ", "かな漢字", LearnedKind::kOrthographic)}),
      "かなかんじ");
  t.Append("か", "か");
  t.Append("な", "な");
  t.Append("漢", "感");
  t.Append("字", "字");
  EXPECT_EQ(LearnedChars(t), std::vector<bool>({false, false, true, false}));
}

// Conflicting corrections (ctx-learn): 今 -> いま at the end of a text, and
// いま -> 今 before やってます.
LearnedContext EndContext(std::string left = "") {
  LearnedContext c;
  c.left = std::move(left);
  c.right_end = true;
  return c;
}

std::shared_ptr<const LearnedBias> Conflict(LearnedContext a,
                                            LearnedContext b) {
  return Bias({Entry("いま", "いま", LearnedKind::kOrthographic, {a}, "今"),
               Entry("いま", "今", LearnedKind::kOrthographic, {b}, "いま")});
}

TEST(ConflictTest, TheRightContextDecides) {
  const auto bias = Conflict(EndContext(), Context("", "やってます"));
  // At the end: 今 -> いま (the model wrote 今).
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "いま"), "今"),
            Strings{"いま:300"});
  // Before やってます: 今 is the entry's and the model writes いま: it
  // applies where the model wrote いま; the older entry gives no bias.
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "いまやってます"), "今"),
            Strings{});
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "いまやってます"), "い"),
            Strings{"今:300"});
  // Another right context: neither matches, the model decides.
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "いまから"), "今"), Strings{});
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "いまが"), "い"), Strings{});
  // A punctuation mark ends a text too.
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "いま。"), "今"),
            Strings{"いま:300"});
}

TEST(ConflictTest, ARightContextBeingTypedMatchesByPrefix) {
  const auto bias = Conflict(EndContext(), Context("", "やってます"));
  // いまや: the end context no longer matches, やってます's prefix does.
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "いまや"), "今"), Strings{});
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "いまや"), "い"),
            Strings{"今:300"});
}

TEST(ConflictTest, TheLeftContextDecidesWhenTheRightDoesNot) {
  const auto bias = Conflict(EndContext("もう"), EndContext("ただ"));
  const auto at = [&](absl::string_view left, absl::string_view top) {
    return Targets(LearnedBias::Tracker(bias, "いま", left), top);
  };
  EXPECT_EQ(at("もう", "今"), Strings{"いま:300"});
  EXPECT_EQ(at("ただ", "い"), Strings{"今:300"});
  EXPECT_EQ(at("昨日", "今"), Strings{});  // neither: the model decides
}

TEST(ConflictTest, TheNewerEntryWinsATie) {
  const auto bias = Conflict(EndContext(), EndContext());
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "いま"), "今"), Strings{});
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "いま"), "い"),
            Strings{"今:300"});
}

TEST(ConflictTest, ANonConflictedEntryIsAsBefore) {
  // Two homophones of one reading that are not each other's correction.
  const auto bias =
      Bias({Entry("きかい", "機会", LearnedKind::kOrthographic, {}, "器械"),
            Entry("きかい", "機械", LearnedKind::kOrthographic, {}, "器械")});
  EXPECT_EQ(Targets(LearnedBias::Tracker(bias, "きかい"), "器").size(), 2u);
}

TEST(LearnedBiasTest, DropsASurfaceTheOutputLeaves) {
  LearnedBias::Tracker t(Bias({Name("きかい", "機会")}), "きかい");
  t.Append("機", "");
  t.Append("械", "");
  EXPECT_EQ(Targets(t), Strings{});
}

TEST(LearnedBiasTest, KatakanaReading) {
  LearnedBias::Tracker t(Bias({Name("きかい", "機会")}), "キカイ");
  EXPECT_EQ(Targets(t), Strings{"機会:300"});
}

TEST(LearnedBiasTest, MultiTokenCharacters) {
  // 髙 (U+9AD9) written as three byte tokens.
  const std::string taka = "髙";
  LearnedBias::Tracker t(Bias({Name("たかはし", "髙橋")}), "たかはし");
  t.Append(taka.substr(0, 1), "");
  // No new start inside a character, the surface goes on.
  EXPECT_EQ(Targets(t), Strings{std::string("髙橋").substr(1) + ":300"});
  t.Append(taka.substr(1, 2), "");
  EXPECT_EQ(Targets(t), Strings{"橋:300"});
}

TEST(LearnedBiasTest, AfterAKanjiEveryPositionItMayEndAtIsAStart) {
  // 機 may stand for き, きか, ...: かい starts at one of them.
  LearnedBias::Tracker t(Bias({Name("かい", "会")}), "きかい");
  t.Append("機", "");
  EXPECT_EQ(Targets(t), Strings{"会:300"});
}

TEST(LearnedBiasTest, UntilWritten) {
  // An occurrence written otherwise does not count; once written, no more.
  LearnedBias::Tracker t(Bias({Name("ねこ", "ネコ")}), "ねこがねこがねこ");
  t.Append("猫", "");
  t.Append("が", "");
  EXPECT_EQ(Targets(t), Strings{"ネコ:300"});
  t.Append("ネ", "");
  t.Append("コ", "");
  EXPECT_EQ(Targets(t), Strings{"がねこ:300"});  // the kana after the pin
  t.Append("が", "");
  EXPECT_EQ(Targets(t), Strings{});
}

TEST(LearnedBiasTest, TriggerOnTheOriginal) {
  // 感じ corrected to かんじ: pushed only where zenz would write 感じ.
  const LearnedEntry e = Entry("かんじ", "かんじ", LearnedKind::kOrthographic,
                               {Context("いい")}, "感じ");
  LearnedBias::Tracker t(Bias({e}), "このかんじ");
  t.Append("この", "この");
  EXPECT_EQ(Targets(t, "感"), Strings{"かんじ:300"});
  EXPECT_EQ(Targets(t, "感じ"), Strings{"かんじ:300"});
  EXPECT_EQ(Targets(t, "漢"), Strings{});
  EXPECT_EQ(Targets(t, ""), Strings{});  // the end of the output
  EXPECT_EQ(Targets(t, "感じる"), Strings{});  // not a prefix of 感じ
  // Once started, it goes on whatever zenz would write next.
  t.Append("か", "感");
  EXPECT_EQ(Targets(t, "ん"), Strings{"んじ:300"});
  EXPECT_EQ(Targets(t, "漢"), Strings{"んじ:300"});
}

TEST(LearnedBiasTest, NotStartedWithoutTheTrigger) {
  const LearnedEntry e = Entry("きかい", "機会", LearnedKind::kOrthographic,
                               {}, "機械");
  LearnedBias::Tracker t(Bias({e}), "きかい");
  t.Append("機", "木");
  EXPECT_EQ(Targets(t, "械"), Strings{});
  LearnedBias::Tracker u(Bias({e}), "きかい");
  u.Append("機", "機");
  EXPECT_EQ(Targets(u, "械"), Strings{"会:300"});
}

TEST(LearnedBiasTest, TriggerOnlyWhereTheEntryIsTriggered) {
  // A name whose original zenz does not write here applies all the same
  // (正仁 corrected to 雅人, zenz writing まさひと).
  LearnedEntry name = Entry("まさひと", "雅人", LearnedKind::kName, {}, "正仁");
  name.triggered = false;
  LearnedBias::Tracker t(Bias({name}), "まさひと");
  EXPECT_EQ(Targets(t, "ま"), Strings{"雅人:300"});
  // Triggered without an original: never.
  LearnedEntry none = Entry("きかい", "機会", LearnedKind::kHomophone);
  none.original.clear();
  none.triggered = true;
  none.contexts = {Context("いい")};
  LearnedBias::Tracker v(Bias({none}), "きかい", "いい", {{0, "きかい"}});
  EXPECT_EQ(Targets(v, "機"), Strings{});
}

TEST(LearnedBiasTest, Contexts) {
  // Recorded after いい, before があれば: bonus 3 x the context weight.
  const LearnedEntry e =
      Entry("きかい", "機会", LearnedKind::kHomophone, {Context("いい", "があれば")});
  {  // left and right
    LearnedBias::Tracker t(Bias({e}), "いいきかいがあれば");
    t.Append("いい", "");
    EXPECT_EQ(Targets(t), Strings{"機会:399"});
  }
  {  // left only
    LearnedBias::Tracker t(Bias({e}), "いいきかいを");
    t.Append("いい", "");
    EXPECT_EQ(Targets(t), Strings{"機会:300"});
  }
  {  // right only, the left context before the conversion counts
    LearnedBias::Tracker t(Bias({e}), "きかいがあれば", "新しい");
    EXPECT_EQ(Targets(t), Strings{"機会:201"});
  }
  {  // the left context ends with the learned left
    LearnedBias::Tracker t(Bias({e}), "きかいを", "とてもいい");
    EXPECT_EQ(Targets(t), Strings{"機会:300"});
  }
  {  // none: a homophone is not pushed
    LearnedBias::Tracker t(Bias({e}), "きかいを");
    EXPECT_EQ(Targets(t), Strings{});
  }
  {  // two segments to the left
    LearnedEntry f = e;
    f.contexts[0].right.clear();
    f.contexts[0].left2 = "また";
    LearnedBias::Tracker t(Bias({f}), "きかいを", "またいい");
    EXPECT_EQ(Targets(t), Strings{"機会:399"});
  }
  {  // a right context of function words only is no match
    LearnedEntry f = e;
    f.contexts[0].right = "を";
    LearnedBias::Tracker t(Bias({f}), "きかいを");
    EXPECT_EQ(Targets(t), Strings{});
  }
}

TEST(LearnedBiasTest, HomophonePromotedByTwoLeftContexts) {
  const LearnedEntry once =
      Entry("きかい", "機会", LearnedKind::kHomophone, {Context("いい")});
  LearnedBias::Tracker t(Bias({once}), "きかいを");
  EXPECT_EQ(Targets(t), Strings{});
  const LearnedEntry twice = Entry("きかい", "機会", LearnedKind::kHomophone,
                                   {Context("いい"), Context("よい")});
  LearnedBias::Tracker u(Bias({twice}), "きかいを");
  // Two corrections in two contexts: 3 x 0.33 x the support of two wins.
  EXPECT_EQ(Targets(u), Strings{"機会:145"});
}

TEST(LearnedBiasTest, PinsTheReadingAfterTheSurface) {
  LearnedBias::Tracker t(Bias({Name("あゆみ", "歩")}), "あゆみちゃん");
  EXPECT_FALSE(t.pinned());
  EXPECT_TRUE(t.Fits("美"));
  t.Append("歩", "");
  EXPECT_TRUE(t.pinned());
  EXPECT_FALSE(t.Fits("み"));
  EXPECT_TRUE(t.Fits("ち"));
  // A kanji may stand for the reading that follows, but the kana of it
  // get the bonus for the next token.
  EXPECT_TRUE(t.Fits("美"));
  EXPECT_EQ(Targets(t), Strings{"ちゃん:300"});
  t.Append("ち", "");
  EXPECT_EQ(Targets(t), Strings{});
}

TEST(LearnedBiasTest, NoPinWhenTheSurfaceIsLeft) {
  LearnedBias::Tracker t(Bias({Name("あゆみ", "歩")}), "あゆみちゃん");
  t.Append("亜", "");
  EXPECT_FALSE(t.pinned());
  EXPECT_TRUE(t.Fits("み"));
}

TEST(LearnedBiasTest, ASurfaceTheBiasStartedIsForcedToItsEnd) {
  // The model would have written ヒ: the bias started 光瑠, which is
  // written to its end.
  LearnedBias::Tracker t(Bias({Name("ひかる", "光瑠")}), "ひかるとみた");
  EXPECT_EQ(t.Forced(), "");
  t.Append("光", "ヒ");
  EXPECT_EQ(t.Forced(), "瑠");
  t.Append("瑠", "る");
  EXPECT_EQ(t.Forced(), "");
  // So is one where the model's own token is not a start of the surface.
  LearnedBias::Tracker u(Bias({Name("ひかる", "光瑠")}), "ひかる");
  u.Append("光", "光る");
  EXPECT_EQ(u.Forced(), "瑠");
  // The model would have ended the output: the bias started it.
  LearnedBias::Tracker v(Bias({Name("ひかる", "光瑠")}), "ひかる");
  v.Append("光", "");
  EXPECT_EQ(v.Forced(), "瑠");
}

TEST(LearnedBiasTest, NothingForcedWhereTheModelStartedTheSurface) {
  LearnedBias::Tracker t(Bias({Name("ひかる", "光瑠")}), "ひかる");
  t.Append("光", "光");
  EXPECT_EQ(t.Forced(), "");
  // Left again freely.
  t.Append("る", "る");
  EXPECT_EQ(Targets(t), Strings{});
  // Written in one token: nothing left to force.
  LearnedBias::Tracker u(Bias({Name("ひかる", "光瑠")}), "ひかる");
  u.Append("光瑠", "ヒ");
  EXPECT_EQ(u.Forced(), "");
}

TEST(LearnedBiasTest, DictionaryWordsOnlyAtMozcsSegments) {
  const auto bias = Bias({Word("きたの", "北野")});
  // Mozc: きたの|に|ひっこした: a segment of its own.
  {
    LearnedBias::Tracker t(bias, "きたのにひっこした", "",
                           {{0, "きたの"}, {4, "ひっこし"}});
    EXPECT_EQ(Targets(t), Strings{"北野:300"});
  }
  // Mozc: きたの|くに as 北の|国: the segment's content word is きた.
  {
    LearnedBias::Tracker t(bias, "きたのくに", "", {{0, "きた"}, {3, "くに"}});
    EXPECT_EQ(Targets(t), Strings{});
  }
  // The right reading at another position: not there.
  {
    LearnedBias::Tracker t(bias, "ほらきたのに", "", {{0, "ほら"}, {2, "きたの"}});
    EXPECT_EQ(Targets(t), Strings{});
    t.Append("ほら", "");
    EXPECT_EQ(Targets(t), Strings{"北野:300"});
  }
  {
    LearnedBias::Tracker t(bias, "ほらきたのに", "", {{0, "ほら"}, {3, "きたの"}});
    t.Append("ほら", "");
    EXPECT_EQ(Targets(t), Strings{});
  }
  // No conversion of Mozc at hand: dictionary words do not apply.
  {
    LearnedBias::Tracker t(bias, "きたのに");
    EXPECT_EQ(Targets(t), Strings{});
  }
  // A katakana content key is its hiragana.
  {
    LearnedBias::Tracker t(bias, "きたのに", "", {{0, "キタノ"}});
    EXPECT_EQ(Targets(t), Strings{"北野:300"});
  }
}

TEST(LearnedBiasTest, AForcedWordIsForcedFromItsFirstToken) {
  const auto bias = Bias({ForcedWord("きたの", "北野")});
  // Where Mozc's conversion has it as a segment: written from the start,
  // whatever the model would write (the bonus as for any word).
  {
    LearnedBias::Tracker t(bias, "ほらきたのに", "",
                           {{0, "ほら"}, {2, "きたの"}});
    EXPECT_EQ(t.Forced(), "");
    t.Append("ほら", "ほら");
    EXPECT_EQ(t.Forced(), "北野");
    EXPECT_EQ(Targets(t, "来"), Strings{"北野:300"});
    t.Append("北", "北");  // even where the model chose it: to its end
    EXPECT_EQ(t.Forced(), "野");
    t.Append("野", "野");
    EXPECT_EQ(t.Forced(), "");
    EXPECT_TRUE(t.pinned());
    // Written here: the kana after it are pushed (the pin), it is not.
    EXPECT_EQ(Targets(t), Strings{"に:300"});
  }
  // At each segment of its reading, not only once; a word of medium
  // priority only once (§6).
  {
    LearnedBias::Tracker t(Bias({ForcedWord("ひかる", "光瑠")}),
                           "ひかるとひかる", "", {{0, "ひかる"}, {4, "ひかる"}});
    EXPECT_EQ(t.Forced(), "光瑠");
    t.Append("光瑠", "光");
    EXPECT_EQ(t.Forced(), "");
    t.Append("と", "と");
    EXPECT_EQ(t.Forced(), "光瑠");
    t.Append("光", "ひ");
    EXPECT_EQ(t.Forced(), "瑠");
    LearnedBias::Tracker u(Bias({Word("ひかる", "光瑠")}), "ひかるとひかる", "",
                           {{0, "ひかる"}, {4, "ひかる"}});
    u.Append("光瑠", "光");
    u.Append("と", "と");
    EXPECT_EQ(u.Forced(), "");
    EXPECT_EQ(Targets(u), Strings{});
  }
  // Inside another word of Mozc's conversion (北の|国): nothing.
  {
    LearnedBias::Tracker t(bias, "きたのくに", "", {{0, "きた"}, {3, "くに"}});
    EXPECT_EQ(t.Forced(), "");
    EXPECT_EQ(Targets(t), Strings{});
  }
  // No conversion of Mozc at hand: nothing.
  {
    LearnedBias::Tracker t(bias, "きたのに");
    EXPECT_EQ(t.Forced(), "");
  }
  // Only where the output is surely at its start: after 太 or 太田, which
  // may end at more than one position of おおたの, it is pushed; after の,
  // forced.
  {
    LearnedBias::Tracker t(Bias({ForcedWord("ひかる", "光瑠")}),
                           "おおたのひかる", "", {{0, "おおた"}, {4, "ひかる"}});
    t.Append("太", "太");
    EXPECT_GT(t.aligned().Ends().size(), 1);
    EXPECT_EQ(t.Forced(), "");
    t.Append("田", "田");
    EXPECT_EQ(t.Forced(), "");
    t.Append("の", "の");
    EXPECT_EQ(t.aligned().Ends(), std::vector<size_t>{4});
    EXPECT_EQ(t.Forced(), "光瑠");
  }
  // Not inside a surface being written.
  {
    LearnedBias::Tracker t(
        Bias({ForcedWord("らき", "良樹"), Name("ほらき", "法螺木")}),
        "ほらきた", "", {{0, "ほ"}, {1, "らき"}});
    t.Append("法", "法");  // the model's own: not forced
    // 良樹 may start after 法 (read ほ), but 法螺木 is being written.
    EXPECT_EQ(Targets(t), (Strings{"螺木:300", "良樹:300"}));
    EXPECT_EQ(t.Forced(), "");
  }
  // A word of medium priority is pushed, not forced.
  {
    LearnedBias::Tracker t(Bias({Word("きたの", "北野")}), "きたのに", "",
                           {{0, "きたの"}});
    EXPECT_EQ(t.Forced(), "");
    t.Append("北", "北");
    EXPECT_EQ(t.Forced(), "");
  }
}

TEST(LearnedBiasTest, ForcedWordsThatShareTheirReadingArePushed) {
  // Two words of high priority for はし: neither is forced, both pushed.
  const auto bias = Bias({ForcedWord("はし", "橋"), ForcedWord("はし", "箸"),
                          ForcedWord("かわ", "川")});
  EXPECT_FALSE(bias->entries()[0].forced);
  EXPECT_FALSE(bias->entries()[1].forced);
  EXPECT_TRUE(bias->entries()[2].forced);
  LearnedBias::Tracker t(bias, "はし", "", {{0, "はし"}});
  EXPECT_EQ(t.Forced(), "");
  EXPECT_EQ(Targets(t), (Strings{"橋:300", "箸:300"}));
  // One of high and one of medium priority: the one of high is forced.
  LearnedBias::Tracker u(Bias({ForcedWord("はし", "橋"), Word("はし", "箸")}),
                         "はし", "", {{0, "はし"}});
  EXPECT_EQ(u.Forced(), "橋");
}

TEST(LearnedBiasTest, CorrectionsAreNotBoundToSegments) {
  LearnedBias::Tracker t(Bias({Name("きたの", "北野")}), "きたのくに", "",
                         {{0, "きた"}, {3, "くに"}});
  EXPECT_EQ(Targets(t), Strings{"北野:300"});
}

TEST(LearnedBiasTest, EntriesThatDoNotOccurGiveNothing) {
  LearnedBias::Tracker t(Bias({Name("ねこ", "猫"), Name("", "空"),
                               Name("きかい", "")}),
                         "きかいがすき");
  EXPECT_EQ(Targets(t), Strings{});
  t.Append("機械がすき", "");
  EXPECT_EQ(Targets(t), Strings{});
  EXPECT_FALSE(t.pinned());
}

}  // namespace
}  // namespace mozc::zenz
