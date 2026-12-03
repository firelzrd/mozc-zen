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

#include "zenz/dictionary_reading.h"

#include <string>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "testing/gunit.h"

namespace mozc::zenz {
namespace {

// A dictionary of (key, value) words.
class WordsDictionary : public dictionary::DictionaryInterface {
 public:
  explicit WordsDictionary(std::vector<std::pair<std::string, std::string>> w)
      : words_(std::move(w)) {}

  void LookupPrefix(absl::string_view key, Callback* callback) const override {
    for (const auto& [k, v] : words_) {
      if (!absl::StartsWith(key, k)) continue;
      dictionary::Token token;
      token.key = k;
      token.value = v;
      if (callback->OnToken(k, k, std::move(token)) ==
          Callback::TRAVERSE_DONE) {
        return;
      }
    }
  }

 private:
  std::vector<std::pair<std::string, std::string>> words_;
};

const WordsDictionary& Dictionary() {
  static const auto* dictionary = new WordsDictionary({
      {"こうこう", "高校"},
      {"こう", "高"},
      {"こう", "校"},
      {"き", "機"},
      {"しゅ", "種"},
      {"きしゅ", "機種"},
      {"がっこう", "学校"},
      {"て", "手"},
      {"ま", "間"},
  });
  return *dictionary;
}

TEST(DictionaryReadingTest, WordsReadAsTheirKeys) {
  EXPECT_TRUE(DictionaryReads(Dictionary(), "機種", "きしゅ"));
  EXPECT_TRUE(DictionaryReads(Dictionary(), "高校", "こうこう"));
  EXPECT_TRUE(DictionaryReads(Dictionary(), "学校", "がっこう"));
  // Made of words (or characters) of the dictionary.
  EXPECT_TRUE(DictionaryReads(Dictionary(), "手間", "てま"));
  EXPECT_TRUE(DictionaryReads(Dictionary(), "高校", "こうこう"));
}

TEST(DictionaryReadingTest, WrittenPastTheReadingDoesNotRead) {
  EXPECT_FALSE(DictionaryReads(Dictionary(), "機種機", "きしゅ"));
  EXPECT_FALSE(DictionaryReads(Dictionary(), "高校高校", "こうこう"));
  EXPECT_FALSE(DictionaryReads(Dictionary(), "学校学校", "がっこう"));
  EXPECT_FALSE(DictionaryReads(Dictionary(), "高校生高校生", "こうこうせい"));
}

TEST(DictionaryReadingTest, ShortOfTheReadingDoesNotRead) {
  EXPECT_FALSE(DictionaryReads(Dictionary(), "機", "きしゅ"));
  EXPECT_FALSE(DictionaryReads(Dictionary(), "機種", "きし"));
}

TEST(DictionaryReadingTest, ANoneWordDoesNotRead) {
  EXPECT_FALSE(DictionaryReads(Dictionary(), "騎手", "きしゅ"));
}

}  // namespace
}  // namespace mozc::zenz
