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

#include "zen/learning/bias_builder.h"

#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/pos_matcher.h"
#include "testing/gunit.h"
#include "zen/learning/fake_user_dictionary.h"
#include "zenz/learned_bias.h"

namespace mozc::zen {
namespace {

using ::mozc::dictionary::Token;
using ::mozc::zenz::LearnedEntry;
using ::mozc::zenz::LearnedKind;

TEST(UserDictionaryEntriesTest, TheWordsByTheirPos) {
  const testing::MockDataManager data_manager;
  const dictionary::PosMatcher pos_matcher(data_manager.GetPosMatcherData());
  const uint16_t noun = pos_matcher.GetGeneralNounId();
  const uint16_t name = pos_matcher.GetFirstNameId();
  const uint16_t place = pos_matcher.GetUniqueNounId();
  auto word = [](const char* key, const char* value, uint16_t id) {
    return Token(key, value, 0, id, id, Token::USER_DICTIONARY);
  };
  FakeUserDictionary user_dictionary;
  user_dictionary.SetWords({
      word("まさひと", "正仁", name),
      word("はし", "橋", noun),
      word("ぞうさん", "象さん", place),
      word("はし", "箸", noun),     // suppressed
      word("まさひと", "正仁", noun),  // the same word again: one entry
      word("はし", "端", noun),
      word("はし", "端", name),  // a proper noun too: kName
  });
  user_dictionary.Suppress("はし", "箸");

  const std::vector<LearnedEntry> entries =
      UserDictionaryEntries(user_dictionary, pos_matcher);
  using E = std::tuple<std::string, std::string, LearnedKind>;
  std::vector<E> got;
  for (const LearnedEntry& e : entries) {
    got.emplace_back(e.reading, e.surface, e.kind);
    EXPECT_TRUE(e.original.empty());
    EXPECT_FALSE(e.triggered);
    EXPECT_TRUE(e.contexts.empty());
  }
  EXPECT_EQ(got, (std::vector<E>{{"まさひと", "正仁", LearnedKind::kName},
                                 {"はし", "橋", LearnedKind::kDictionary},
                                 {"ぞうさん", "象さん", LearnedKind::kName},
                                 {"はし", "端", LearnedKind::kName}}));
}

TEST(UserDictionaryEntriesTest, ThePriorityOfTheWords) {
  const testing::MockDataManager data_manager;
  const dictionary::PosMatcher pos_matcher(data_manager.GetPosMatcherData());
  const uint16_t noun = pos_matcher.GetGeneralNounId();
  auto word = [&](const char* key, const char* value,
                  Token::AttributesBitfield priority) {
    return Token(key, value, 0, noun, noun, Token::USER_DICTIONARY | priority);
  };
  FakeUserDictionary user_dictionary;
  user_dictionary.SetWords({
      word("はし", "橋", Token::NONE),                 // medium
      word("かき", "牡蠣", Token::USER_PRIORITY_LOW),  // low: none
      word("きたの", "北野", Token::USER_PRIORITY_HIGH),
      // The same word of low and of high priority: forced.
      word("まこと", "誠", Token::USER_PRIORITY_LOW),
      word("まこと", "誠", Token::USER_PRIORITY_HIGH),
  });

  const std::vector<LearnedEntry> entries =
      UserDictionaryEntries(user_dictionary, pos_matcher);
  using E = std::tuple<std::string, std::string, bool>;
  std::vector<E> got;
  for (const LearnedEntry& e : entries) {
    got.emplace_back(e.reading, e.surface, e.forced);
  }
  EXPECT_EQ(got, (std::vector<E>{{"はし", "橋", false},
                                 {"きたの", "北野", true},
                                 {"まこと", "誠", true}}));
}

TEST(UserDictionaryEntriesTest, NoWords) {
  const testing::MockDataManager data_manager;
  const dictionary::PosMatcher pos_matcher(data_manager.GetPosMatcherData());
  const FakeUserDictionary user_dictionary;
  EXPECT_TRUE(UserDictionaryEntries(user_dictionary, pos_matcher).empty());
}

}  // namespace
}  // namespace mozc::zen
