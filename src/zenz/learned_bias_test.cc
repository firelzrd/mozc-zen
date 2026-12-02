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
                   int count, std::vector<LearnedContext> contexts = {}) {
  return {std::move(reading), std::move(surface), kind, count,
          std::move(contexts)};
}

LearnedContext Context(std::string left, std::string right = "",
                       std::string left2 = "") {
  return {std::move(left), std::move(left2), std::move(right), 1};
}

// A name recorded three times: the full bonus (3) in any context.
LearnedEntry Name(std::string reading, std::string surface) {
  return Entry(std::move(reading), std::move(surface), LearnedKind::kName, 3);
}

std::shared_ptr<const LearnedBias> Bias(std::vector<LearnedEntry> entries) {
  return std::make_shared<const LearnedBias>(std::move(entries));
}

// "rest:bonus" of each target, the bonus in hundredths.
Strings Targets(const LearnedBias::Tracker& t) {
  Strings out;
  for (const LearnedBias::Target& target : t.Targets()) {
    out.push_back(std::string(target.rest) + ":" +
                  std::to_string(std::lround(target.bonus * 100)));
  }
  return out;
}

TEST(StrengthPolicyTest, Table) {
  const LearnedKind kName = LearnedKind::kName;
  const LearnedKind kDictionary = LearnedKind::kDictionary;
  const LearnedKind kOrthographic = LearnedKind::kOrthographic;
  const LearnedKind kKana = LearnedKind::kKana;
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
      // bonus 3 x context weight x count weight (1: 0.7, 2: 0.85, 3+: 1)
      {"name, no context", Entry("", "", kName, 1), {}, 3 * 1.0 * 0.7},
      {"dictionary, count 3", Entry("", "", kDictionary, 3), {}, 3.0},
      {"count 5 as 3", Entry("", "", kDictionary, 5), {}, 3.0},
      {"count 0 as 1", Entry("", "", kDictionary, 0), {}, 3 * 0.7},
      {"orthographic, none matches",
       Entry("", "", kOrthographic, 2, {Context("a")}), {none},
       3 * 1.0 * 0.85},
      {"homophone, none matches",
       Entry("", "", kHomophone, 1, {Context("a", "があれば")}), {none}, 0.0},
      {"kana, none matches", Entry("", "", kKana, 3, {Context("a")}), {none},
       0.0},
      {"homophone, left", Entry("", "", kHomophone, 1, {Context("a")}), {left},
       3 * 1.0 * 0.7},
      {"homophone, left and right",
       Entry("", "", kHomophone, 1, {Context("a", "があれば")}), {both},
       3 * 1.33 * 0.7},
      {"homophone, two to the left",
       Entry("", "", kHomophone, 1, {Context("a", "", "b")}), {left2},
       3 * 1.33 * 0.7},
      {"homophone, right only",
       Entry("", "", kHomophone, 1, {Context("a", "があれば")}), {right},
       3 * 0.67 * 0.7},
      {"right only on function words does not count",
       Entry("", "", kHomophone, 1, {Context("a", "する")}), {right}, 0.0},
      {"left and right on function words: left",
       Entry("", "", kHomophone, 1, {Context("a", "をする")}), {both},
       3 * 1.0 * 0.7},
      {"name, right only (the right-only weight)",
       Entry("", "", kName, 3, {Context("a", "さんに")}), {right}, 3 * 0.67},
      {"the best of the contexts",
       Entry("", "", kHomophone, 2,
             {Context("a", "があれば"), Context("b")}),
       {right, left}, 3 * 1.0 * 0.85},
      {"kana after two left contexts: promoted",
       Entry("", "", kKana, 2, {Context("a"), Context("b")}), {none, none},
       3 * 0.33 * 0.85},
      {"homophone after two left contexts: promoted",
       Entry("", "", kHomophone, 3, {Context("a"), Context("b")}),
       {none, none}, 3 * 0.33},
      {"the same left twice: not promoted",
       Entry("", "", kKana, 2, {Context("a", "は"), Context("a", "が")}),
       {none, none}, 0.0},
      {"empty lefts: not promoted",
       Entry("", "", kKana, 2, {Context("", "は"), Context("", "が")}),
       {none, none}, 0.0},
      {"promoted, a left match still weighs more",
       Entry("", "", kHomophone, 3, {Context("a"), Context("b")}),
       {none, left}, 3.0},
  };
  for (const Case& c : cases) {
    EXPECT_NEAR(StrengthPolicy(c.entry, c.matches), c.bonus, 1e-9) << c.name;
  }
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
  t.Append("い");
  t.Append("い");
  EXPECT_EQ(Targets(t), Strings{"機会:300"});
  t.Append("機");
  EXPECT_EQ(Targets(t), Strings{"会:300"});
  t.Append("会");
  EXPECT_EQ(Targets(t), Strings{});
}

TEST(LearnedBiasTest, DropsASurfaceTheOutputLeaves) {
  LearnedBias::Tracker t(Bias({Name("きかい", "機会")}), "きかい");
  t.Append("機");
  t.Append("械");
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
  t.Append(taka.substr(0, 1));
  // No new start inside a character, the surface goes on.
  EXPECT_EQ(Targets(t), Strings{std::string("髙橋").substr(1) + ":300"});
  t.Append(taka.substr(1, 2));
  EXPECT_EQ(Targets(t), Strings{"橋:300"});
}

TEST(LearnedBiasTest, AfterAKanjiEveryPositionItMayEndAtIsAStart) {
  // 機 may stand for き, きか, ...: かい starts at one of them.
  LearnedBias::Tracker t(Bias({Name("かい", "会")}), "きかい");
  t.Append("機");
  EXPECT_EQ(Targets(t), Strings{"会:300"});
}

TEST(LearnedBiasTest, UntilWritten) {
  // An occurrence written otherwise does not count; once written, no more.
  LearnedBias::Tracker t(Bias({Name("ねこ", "ネコ")}), "ねこがねこがねこ");
  t.Append("猫");
  t.Append("が");
  EXPECT_EQ(Targets(t), Strings{"ネコ:300"});
  t.Append("ネ");
  t.Append("コ");
  EXPECT_EQ(Targets(t), Strings{"がねこ:300"});  // the kana after the pin
  t.Append("が");
  EXPECT_EQ(Targets(t), Strings{});
}

TEST(LearnedBiasTest, Contexts) {
  // Recorded once after いい, before があれば: bonus 3 x 0.7 x the context.
  const LearnedEntry e = Entry("きかい", "機会", LearnedKind::kHomophone, 1,
                               {Context("いい", "があれば")});
  {  // left and right
    LearnedBias::Tracker t(Bias({e}), "いいきかいがあれば");
    t.Append("いい");
    EXPECT_EQ(Targets(t), Strings{"機会:279"});
  }
  {  // left only
    LearnedBias::Tracker t(Bias({e}), "いいきかいを");
    t.Append("いい");
    EXPECT_EQ(Targets(t), Strings{"機会:210"});
  }
  {  // right only, the left context before the conversion counts
    LearnedBias::Tracker t(Bias({e}), "きかいがあれば", "新しい");
    EXPECT_EQ(Targets(t), Strings{"機会:141"});
  }
  {  // the left context ends with the learned left
    LearnedBias::Tracker t(Bias({e}), "きかいを", "とてもいい");
    EXPECT_EQ(Targets(t), Strings{"機会:210"});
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
    EXPECT_EQ(Targets(t), Strings{"機会:279"});
  }
  {  // a right context of function words only is no match
    LearnedEntry f = e;
    f.contexts[0].right = "を";
    LearnedBias::Tracker t(Bias({f}), "きかいを");
    EXPECT_EQ(Targets(t), Strings{});
  }
}

TEST(LearnedBiasTest, KanaPreferencePromotedByTwoLeftContexts) {
  const LearnedEntry once = Entry("ねこ", "ネコ", LearnedKind::kKana, 1,
                                  {Context("うちの")});
  LearnedBias::Tracker t(Bias({once}), "ねこがすき");
  EXPECT_EQ(Targets(t), Strings{});
  const LearnedEntry twice = Entry("ねこ", "ネコ", LearnedKind::kKana, 2,
                                   {Context("うちの"), Context("あの")});
  LearnedBias::Tracker u(Bias({twice}), "ねこがすき");
  EXPECT_EQ(Targets(u), Strings{"ネコ:84"});
}

TEST(LearnedBiasTest, PinsTheReadingAfterTheSurface) {
  LearnedBias::Tracker t(Bias({Name("あゆみ", "歩")}), "あゆみちゃん");
  EXPECT_FALSE(t.pinned());
  EXPECT_TRUE(t.Fits("美"));
  t.Append("歩");
  EXPECT_TRUE(t.pinned());
  EXPECT_FALSE(t.Fits("み"));
  EXPECT_TRUE(t.Fits("ち"));
  // A kanji may stand for the reading that follows, but the kana of it
  // get the bonus for the next token.
  EXPECT_TRUE(t.Fits("美"));
  EXPECT_EQ(Targets(t), Strings{"ちゃん:300"});
  t.Append("ち");
  EXPECT_EQ(Targets(t), Strings{});
}

TEST(LearnedBiasTest, NoPinWhenTheSurfaceIsLeft) {
  LearnedBias::Tracker t(Bias({Name("あゆみ", "歩")}), "あゆみちゃん");
  t.Append("亜");
  EXPECT_FALSE(t.pinned());
  EXPECT_TRUE(t.Fits("み"));
}

TEST(LearnedBiasTest, EntriesThatDoNotOccurGiveNothing) {
  LearnedBias::Tracker t(Bias({Name("ねこ", "猫"), Name("", "空"),
                               Name("きかい", "")}),
                         "きかいがすき");
  EXPECT_EQ(Targets(t), Strings{});
  t.Append("機械がすき");
  EXPECT_EQ(Targets(t), Strings{});
  EXPECT_FALSE(t.pinned());
}

}  // namespace
}  // namespace mozc::zenz
