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

#include "gui/dictionary_tool/dictionary_search_index.h"

#include <cstddef>

#include "testing/gmock.h"
#include "testing/gunit.h"

namespace mozc {
namespace gui {
namespace {

using ::testing::ElementsAre;

TEST(DictionarySearchIndexTest, Normalize) {
  EXPECT_EQ(NormalizeForDictionarySearch("カタカナ"), "かたかな");
  EXPECT_EQ(NormalizeForDictionarySearch("ｶﾞｷﾞｸﾞ"), "がぎぐ");
  EXPECT_EQ(NormalizeForDictionarySearch("ひらがな"), "ひらがな");
  EXPECT_EQ(NormalizeForDictionarySearch("ＡｂＣ１２"), "abc12");
  EXPECT_EQ(NormalizeForDictionarySearch("Mozc Zen"), "mozc zen");
  EXPECT_EQ(NormalizeForDictionarySearch("漢字"), "漢字");
  EXPECT_EQ(NormalizeForDictionarySearch(""), "");
}

TEST(DictionarySearchIndexTest, MatchesAnyField) {
  DictionarySearchIndex index;
  index.Add("あんとろぴっく", "Anthropic", "会社");
  index.Add("はし", "橋", "");
  index.Add("はし", "箸", "ハシ（食器）");
  ASSERT_EQ(index.size(), static_cast<size_t>(3));

  // Reading, ignoring hiragana / katakana and width.
  EXPECT_THAT(index.Match(NormalizeForDictionarySearch("アントロ")),
              ElementsAre(true, false, false));
  EXPECT_THAT(index.Match(NormalizeForDictionarySearch("ﾊｼ")),
              ElementsAre(false, true, true));
  // Word, ignoring ASCII case and width.
  EXPECT_THAT(index.Match(NormalizeForDictionarySearch("ＡＮＴＨ")),
              ElementsAre(true, false, false));
  EXPECT_THAT(index.Match(NormalizeForDictionarySearch("箸")),
              ElementsAre(false, false, true));
  // Comment.
  EXPECT_THAT(index.Match(NormalizeForDictionarySearch("食器")),
              ElementsAre(false, false, true));
  EXPECT_THAT(index.Match(NormalizeForDictionarySearch("会社")),
              ElementsAre(true, false, false));
  // No match.
  EXPECT_THAT(index.Match(NormalizeForDictionarySearch("xyz")),
              ElementsAre(false, false, false));
  EXPECT_FALSE(index.ContainsMatch(NormalizeForDictionarySearch("xyz")));
  EXPECT_TRUE(index.ContainsMatch(NormalizeForDictionarySearch("ハ")));
  // An empty keyword matches every entry.
  EXPECT_THAT(index.Match(""), ElementsAre(true, true, true));
  EXPECT_TRUE(index.ContainsMatch(""));
}

TEST(DictionarySearchIndexTest, NoMatchAcrossFieldsOrEntries) {
  DictionarySearchIndex index;
  index.Add("ab", "cd", "ef");
  index.Add("gh", "ij", "kl");
  // Within a field only.
  EXPECT_FALSE(index.ContainsMatch("bc"));
  EXPECT_FALSE(index.ContainsMatch("fg"));
  EXPECT_FALSE(index.ContainsMatch("abcd"));
  EXPECT_THAT(index.Match("kl"), ElementsAre(false, true));
  EXPECT_THAT(index.Match("ab"), ElementsAre(true, false));
  // Several matches in one entry, and in the last one.
  index.Add("aa", "aa", "aa");
  EXPECT_THAT(index.Match("a"), ElementsAre(true, false, true));
}

TEST(DictionarySearchIndexTest, Empty) {
  DictionarySearchIndex index;
  EXPECT_EQ(index.size(), static_cast<size_t>(0));
  EXPECT_FALSE(index.ContainsMatch("a"));
  EXPECT_FALSE(index.ContainsMatch(""));
  EXPECT_TRUE(index.Match("a").empty());
}

}  // namespace
}  // namespace gui
}  // namespace mozc
