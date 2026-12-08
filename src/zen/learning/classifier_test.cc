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

#include "zen/learning/classifier.h"

#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/pos_matcher.h"
#include "dictionary/single_kanji_dictionary.h"
#include "testing/gunit.h"
#include "zenz/learned_bias.h"

namespace mozc::zen {
namespace {

using ::mozc::dictionary::PosMatcher;
using ::mozc::zenz::LearnedKind;

class ClassifierTest : public ::testing::Test {
 protected:
  ClassifierTest()
      : pos_matcher_(data_manager_.GetPosMatcherData()),
        classifier_(pos_matcher_, KanjiVariants(kRows)) {}

  static constexpr std::pair<absl::string_view, absl::string_view> kRows[] = {
      {"髙", "高"},
      {"叱", "𠮟"},  // 異体字
      {"𠮟", "叱"},  // 印刷標準字体: the other way
      {"亞", "亜"},
  };

  const testing::MockDataManager data_manager_;
  const PosMatcher pos_matcher_;
  const Classifier classifier_;
};

// Every branch of Classify, in its order.
TEST_F(ClassifierTest, Table) {
  const std::optional<uint16_t> none;
  const std::optional<uint16_t> unique_noun = pos_matcher_.GetUniqueNounId();
  const std::optional<uint16_t> first_name = pos_matcher_.GetFirstNameId();
  const std::optional<uint16_t> last_name = pos_matcher_.GetLastNameId();
  const std::optional<uint16_t> general_noun = pos_matcher_.GetGeneralNounId();
  const std::optional<Classified> no;
  const std::optional<Classified> name = Classified{LearnedKind::kName, false};
  const std::optional<Classified> ortho =
      Classified{LearnedKind::kOrthographic, false};
  const std::optional<Classified> kana_ortho =
      Classified{LearnedKind::kOrthographic, true};
  const std::optional<Classified> homophone =
      Classified{LearnedKind::kHomophone, true};
  std::string kana32, kana33;
  for (int i = 0; i < 32; ++i) kana32 += "あ";
  kana33 = kana32 + "あ";

  const struct {
    std::string reading, original, chosen;
    std::optional<uint16_t> lid;
    std::optional<Classified> want;
  } kCases[] = {
      // 1. Not learned.
      {"きかい", "機械", "機械", none, no},              // the same
      {"き", "木", "気", none, no},                      // reading too short
      {kana33, "亜", "阿", none, no},                    // reading too long
      {"いち", "一", "1", none, no},                     // ASCII digits
      {"いち", "一", "１", none, no},                    // full-width digits
      {"あい", "愛", "ai", none, no},                    // ASCII
      {"あい", "愛", "", none, no},                      // nothing
      {"ですね", "ですね", "ですね。", none, no},        // punctuation
      {"そうか", "そうか！", "そうか", none, no},        // punctuation
      {"じょんすみす", "ジョンスミス", "ジョン・スミス", none, no},
      {"まさひと", "正人", "正人。", unique_noun, no},  // before the POS
      // 2. kName: any proper noun.
      {"まさひと", "正人", "正仁", unique_noun, name},
      {"まさひと", "まさひと", "正仁", first_name, name},
      {"たかはし", "高橋", "髙橋", last_name, name},
      // never a choice all in kana: the rules below (triggered)
      {"かんじ", "感じ", "かんじ", unique_noun, kana_ortho},
      {"まさひと", "正仁", "まさひと", first_name, kana_ortho},
      {"まさひと", "正仁", "マサヒト", first_name, kana_ortho},
      // 3. kOrthographic: the kanji of one side in the other's, in order.
      {"とりあつかい", "取り扱い", "取扱い", none, ortho},
      // The same symbol written another way: another candidate (、 and ，
      // are not widths of one character); symbols put in or out are not.
      {"きょう", "今日、", "今日，", none, ortho},
      {"きょう", "今日、", "今日", none, no},
      {"こども", "子供", "子ども", none, ortho},
      {"こども", "子ども", "子供", general_noun, ortho},
      // variants (異体字, both ways of 叱 / 𠮟)
      {"たかはし", "高橋", "髙橋", none, ortho},
      {"しかる", "叱る", "𠮟る", none, ortho},
      {"しかる", "𠮟る", "叱る", none, ortho},
      // a side all in kana: triggered
      {"こと", "事", "こと", none, kana_ortho},
      {"ねこ", "ねこ", "猫", general_noun, kana_ortho},
      {"できる", "出来る", "できる", none, kana_ortho},
      {"ねこ", "ネコ", "ねこ", none, kana_ortho},
      {"かんじ", "感じ", "かんじ", none, kana_ortho},
      // 4. kHomophone: any other.
      {"きかい", "機会", "機械", none, homophone},
      {"きかい", "機会", "機械", general_noun, homophone},
      {"うまれる", "生まれる", "産まれる", none, homophone},
      {"かんじ", "感じ", "漢字", none, homophone},
      {"いし", "意思", "意志", none, homophone},
      {kana32, "亜", "阿", none, homophone},  // 32 characters: learned
  };
  for (const auto& c : kCases) {
    EXPECT_EQ(classifier_.Classify(c.reading, c.original, c.chosen, c.lid),
              c.want)
        << c.reading << " " << c.original << " -> " << c.chosen;
  }
}

// ASCII is not recorded (a password), except as the other way to write what
// zenz wrote in kana; a width of the same text has its own classification.
TEST_F(ClassifierTest, AsciiOnlyWhereTheOriginalIsKana) {
  const std::optional<uint16_t> none;
  EXPECT_EQ(classifier_.Classify("あぎ", "アギ", "agi", none),
            (Classified{LearnedKind::kOrthographic, true}));
  EXPECT_EQ(classifier_.Classify("いち", "一", "1", none), std::nullopt);
  EXPECT_EQ(classifier_.Classify("ぱすわーど", "パスワード", "pw123", none),
            (Classified{LearnedKind::kOrthographic, true}));
}

TEST_F(ClassifierTest, AFormOnlyCorrection) {
  EXPECT_EQ(classifier_.ClassifyForm("こんぴゅーた", "コンピュータ"),
            (Classified{LearnedKind::kOrthographic, false}));
  EXPECT_EQ(classifier_.ClassifyForm("ひゃく", "100"), std::nullopt);
  EXPECT_EQ(classifier_.ClassifyForm("あ", "ア"), std::nullopt);  // 1 char
}

TEST_F(ClassifierTest, NoVariantsWithoutTheTable) {
  const Classifier classifier(pos_matcher_, KanjiVariants());
  EXPECT_EQ(classifier.Classify("たかはし", "高橋", "髙橋", std::nullopt),
            (Classified{LearnedKind::kHomophone, true}));
}

TEST(KanjiVariantsTest, LinkedFormsStandForOne) {
  static constexpr std::pair<absl::string_view, absl::string_view> kRows[] = {
      {"叱", "𠮟"}, {"𠮟", "叱"}, {"埓", "埒"}, {"埒", "埓"},
      {"a", "b"},    // not kanji: no matter
      {"亜亜", "亞"},  // not a single character: left out
  };
  const KanjiVariants variants(kRows);
  EXPECT_EQ(variants.Normalize(U'叱'), variants.Normalize(U'𠮟'));
  EXPECT_EQ(variants.Normalize(U'埓'), variants.Normalize(U'埒'));
  EXPECT_NE(variants.Normalize(U'叱'), variants.Normalize(U'埓'));
  EXPECT_EQ(variants.Normalize(U'亞'), U'亞');
  EXPECT_EQ(variants.Normalize(U'猫'), U'猫');
}

TEST(KanjiVariantsTest, ThroughOtherForms) {
  // 1 - 2 and 3 - 2: 1 and 3 are forms of one character too.
  static constexpr std::pair<absl::string_view, absl::string_view> kRows[] = {
      {"嶋", "島"}, {"嶌", "島"}};
  const KanjiVariants variants(kRows);
  EXPECT_EQ(variants.Normalize(U'嶋'), variants.Normalize(U'嶌'));
  EXPECT_EQ(variants.Normalize(U'嶋'), variants.Normalize(U'島'));
}

TEST(KanjiVariantsTest, TheDataSetsTable) {
  const testing::MockDataManager data_manager;
  const auto dictionary = std::make_from_tuple<dictionary::SingleKanjiDictionary>(
      data_manager.GetSingleKanjiRewriterData());
  const KanjiVariants variants(dictionary);
  EXPECT_EQ(variants.Normalize(U'亞'), variants.Normalize(U'亜'));
  EXPECT_EQ(variants.Normalize(U'髙'), variants.Normalize(U'高'));
  EXPECT_EQ(variants.Normalize(U'叱'), variants.Normalize(U'𠮟'));
}

// A dictionary with the given tokens (LookupExact only).
class FakeDictionary : public dictionary::DictionaryInterface {
 public:
  explicit FakeDictionary(std::vector<dictionary::Token> tokens)
      : tokens_(std::move(tokens)) {}
  void LookupExact(absl::string_view key, Callback* callback) const override {
    for (const dictionary::Token& token : tokens_) {
      if (token.key == key) callback->OnToken(key, key, token);
    }
  }

 private:
  std::vector<dictionary::Token> tokens_;
};

TEST(LookupLidTest, TheLowestCostTokenOfTheWord) {
  using dictionary::Token;
  const FakeDictionary dictionary({
      Token("まさひと", "正仁", 3000, 10, 10, Token::NONE),
      Token("まさひと", "正仁", 2000, 20, 20, Token::USER_DICTIONARY),
      Token("まさひと", "正人", 1000, 30, 30, Token::NONE),
      Token("まさひとさん", "正仁さん", 100, 40, 40, Token::NONE),
  });
  EXPECT_EQ(LookupLid(dictionary, "まさひと", "正仁"), 20);
  EXPECT_EQ(LookupLid(dictionary, "まさひと", "正人"), 30);
  EXPECT_EQ(LookupLid(dictionary, "まさひと", "雅人"), std::nullopt);
  EXPECT_EQ(LookupLid(dictionary, "まさ", "正"), std::nullopt);
}

}  // namespace
}  // namespace mozc::zen
