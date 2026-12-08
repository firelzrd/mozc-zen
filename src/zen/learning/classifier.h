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

#ifndef MOZC_ZEN_LEARNING_CLASSIFIER_H_
#define MOZC_ZEN_LEARNING_CLASSIFIER_H_

// The classifier of docs/design_doc/zenz_learning.md §3: what a user's
// correction is learned as (a name, another way of writing the same word,
// a homophone, or nothing), and whether the learned entry needs the
// trigger (§6). The one place these rules live.
//
// Here and not in src/zenz: it needs Mozc's dictionaries (the POS of the
// chosen word, the kanji variant table), which zenz does not depend on.

#include <cstdint>
#include <optional>
#include <utility>

#include "absl/container/flat_hash_map.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/pos_matcher.h"
#include "dictionary/single_kanji_dictionary.h"
#include "zenz/learned_bias.h"

namespace mozc::zen {

// The kanji variant table (data/single_kanji/variant_rule.txt: 異体字,
// 旧字体, ...) as a normalization of single characters: the forms its rows
// link, taken as unordered pairs (some pairs have a row each way), stand
// for one of them.
class KanjiVariants {
 public:
  KanjiVariants() = default;  // none
  // The rows (target, original); a row that is not two single characters
  // is left out.
  explicit KanjiVariants(
      absl::Span<const std::pair<absl::string_view, absl::string_view>> rows);
  // The table compiled into the data set.
  explicit KanjiVariants(const dictionary::SingleKanjiDictionary& dictionary);

  // The form `c` stands for (`c` itself when it has no variant): the same
  // for all the forms the rows link, directly or through others.
  char32_t Normalize(char32_t c) const;

 private:
  void Link(absl::string_view a, absl::string_view b);
  char32_t Find(char32_t c) const;

  // To another form of the class, up to the class's form.
  absl::flat_hash_map<char32_t, char32_t> parent_;
};

// What a correction is learned as; nullopt from Classify: not learned.
struct Classified {
  zenz::LearnedKind kind = zenz::LearnedKind::kHomophone;
  bool triggered = false;  // §6
  bool operator==(const Classified&) const = default;
};

class Classifier {
 public:
  // `pos_matcher`: of the data set the lids come from.
  Classifier(dictionary::PosMatcher pos_matcher, KanjiVariants variants)
      : pos_matcher_(pos_matcher), variants_(std::move(variants)) {}

  // The correction of `original` (what zenz wrote for `reading`) to
  // `chosen`, where `lid` is the POS of (reading, chosen) in the
  // dictionaries (LookupLid; nullopt: in none). In order (§3):
  //  1. not learned: chosen is original; the reading is shorter than 2 or
  //     longer than 32 characters; chosen is digits and ASCII only; the two
  //     differ in symbols only;
  //  2. kName: the POS is a proper noun (PosMatcher::IsUniqueNoun,
  //     名詞,固有名詞: 人名 (FirstName, LastName), 地域, 組織 and 一般),
  //     unless chosen is all in kana;
  //  3. kOrthographic: the kanji of one side are kanji of the other in
  //     order, after the variant normalization (取り扱い / 取扱い,
  //     子供 / 子ども, 髙橋 / 高橋), which takes in a side all in kana
  //     (事 / こと);
  //  4. kHomophone: any other.
  // Triggered (§6): kHomophone, and kOrthographic with a side all in kana.
  // A pure function of its arguments.
  std::optional<Classified> Classify(absl::string_view reading,
                                     absl::string_view original,
                                     absl::string_view chosen,
                                     std::optional<uint16_t> lid) const;

  // A form-only correction (the same canonical text, another width):
  // learned as another way to write it, never triggered (the model writes
  // the text already; the width is put on it at the exit). Not recorded
  // where the reading is too short or too long, or the text is digits and
  // ASCII only.
  std::optional<Classified> ClassifyForm(absl::string_view reading,
                                         absl::string_view surface) const;

 private:
  dictionary::PosMatcher pos_matcher_;
  KanjiVariants variants_;
};

// The POS (lid) of the word (reading, surface) in `dictionary` (Mozc's,
// which looks in the system and the user dictionary) by LookupExact: of
// its lowest-cost token where there are several. nullopt when it is in
// none.
std::optional<uint16_t> LookupLid(
    const dictionary::DictionaryInterface& dictionary,
    absl::string_view reading, absl::string_view surface);

}  // namespace mozc::zen

#endif  // MOZC_ZEN_LEARNING_CLASSIFIER_H_
