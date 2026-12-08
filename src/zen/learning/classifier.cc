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

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/strings/unicode.h"
#include "base/util.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/single_kanji_dictionary.h"
#include "zenz/learned_bias.h"

namespace mozc::zen {
namespace {

using zenz::LearnedKind;

constexpr size_t kMinReadingChars = 2;
constexpr size_t kMaxReadingChars = 32;

// The only character of `s`; nullopt if it has not exactly one.
std::optional<char32_t> SingleChar(absl::string_view s) {
  const std::u32string chars = strings::Utf8ToUtf32(s);
  if (chars.size() != 1) return std::nullopt;
  return chars[0];
}

// A symbol: not a letter of any script (punctuation, brackets, spaces...).
// The middle dot, which Mozc counts as katakana, is punctuation.
bool IsSymbol(char32_t c) {
  return Util::GetScriptType(c) == Util::UNKNOWN_SCRIPT || c == U'・' ||
         c == U'･';
}

bool IsKana(char32_t c) {
  if (IsSymbol(c)) return false;
  const Util::ScriptType type = Util::GetScriptType(c);
  return type == Util::HIRAGANA || type == Util::KATAKANA;
}

// Digits and ASCII only (as Mozc's privacy check: a password, a number).
bool IsDigitsOrAscii(absl::string_view s) {
  for (const char32_t c : Utf8AsChars32(s)) {
    if (c >= 0x80 && Util::GetScriptType(c) != Util::NUMBER) return false;
  }
  return true;
}

bool IsAllKana(absl::string_view s) {
  if (s.empty()) return false;
  for (const char32_t c : Utf8AsChars32(s)) {
    if (!IsKana(c)) return false;
  }
  return true;
}

size_t SymbolCount(absl::string_view s) {
  size_t n = 0;
  for (const char32_t c : Utf8AsChars32(s)) n += IsSymbol(c) ? 1 : 0;
  return n;
}

std::u32string WithoutSymbols(absl::string_view s);

// Symbols put in or taken out (the period of ですね。, the dot of
// ジョン・スミス): not a choice of the user's among forms of the word, and
// not in the reading. The same number of symbols written another way
// (、 and ，) is another candidate, learned as chosen; the same symbol in
// another width is the form layer's (form_layer.md).
bool OnlySymbolsPutInOrOut(absl::string_view original,
                           absl::string_view chosen) {
  return WithoutSymbols(original) == WithoutSymbols(chosen) &&
         SymbolCount(original) != SymbolCount(chosen);
}

std::u32string WithoutSymbols(absl::string_view s) {
  std::u32string out;
  for (const char32_t c : Utf8AsChars32(s)) {
    if (!IsSymbol(c)) out.push_back(c);
  }
  return out;
}

// Whether `a` is `b` with some characters left out (in order).
bool IsSubsequence(const std::u32string& a, const std::u32string& b) {
  size_t i = 0;
  for (const char32_t c : b) {
    if (i < a.size() && a[i] == c) ++i;
  }
  return i == a.size();
}

}  // namespace

KanjiVariants::KanjiVariants(
    absl::Span<const std::pair<absl::string_view, absl::string_view>> rows) {
  for (const auto& [target, original] : rows) Link(target, original);
}

KanjiVariants::KanjiVariants(
    const dictionary::SingleKanjiDictionary& dictionary) {
  dictionary.ForEachVariant(
      [this](absl::string_view target, absl::string_view original) {
        Link(target, original);
      });
}

char32_t KanjiVariants::Find(char32_t c) const {
  for (auto it = parent_.find(c); it != parent_.end();
       it = parent_.find(c)) {
    c = it->second;
  }
  return c;
}

void KanjiVariants::Link(absl::string_view a, absl::string_view b) {
  const std::optional<char32_t> ca = SingleChar(a);
  const std::optional<char32_t> cb = SingleChar(b);
  if (!ca.has_value() || !cb.has_value()) return;
  // A class stands for its smallest code point: the same whatever the
  // order of the rows.
  const char32_t ra = Find(*ca);
  const char32_t rb = Find(*cb);
  if (ra == rb) return;
  parent_[std::max(ra, rb)] = std::min(ra, rb);
  // Kept flat, so that Find takes one step.
  for (auto& [c, p] : parent_) p = Find(p);
}

char32_t KanjiVariants::Normalize(char32_t c) const {
  const auto it = parent_.find(c);
  return it == parent_.end() ? c : it->second;
}

std::optional<Classified> Classifier::Classify(
    absl::string_view reading, absl::string_view original,
    absl::string_view chosen, std::optional<uint16_t> lid) const {
  // 1. Not learned.
  if (chosen == original) return std::nullopt;
  const size_t reading_chars = strings::Utf8ToUtf32(reading).size();
  if (reading_chars < kMinReadingChars || reading_chars > kMaxReadingChars) {
    return std::nullopt;
  }
  // Digits and ASCII are not recorded (a password, a number), except as the
  // other way to write what zenz wrote in kana (あぎ -> agi: its width, full
  // or half, is the form layer's, form_layer.md §6).
  if (IsDigitsOrAscii(chosen) && !IsAllKana(original)) return std::nullopt;
  if (OnlySymbolsPutInOrOut(original, chosen)) return std::nullopt;

  // 2. A proper noun; never a choice all in kana (kana can write any word:
  // the POS does not establish which).
  if (lid.has_value() && pos_matcher_.IsUniqueNoun(*lid) &&
      !IsAllKana(chosen)) {
    return Classified{LearnedKind::kName, /*triggered=*/false};
  }

  // 3. The same word written otherwise: the kanji of one side, normalized,
  // are kanji of the other in order (none, for a side all in kana).
  auto kanji = [this](absl::string_view s) {
    std::u32string out;
    for (const char32_t c : Utf8AsChars32(s)) {
      if (Util::GetScriptType(c) == Util::KANJI) {
        out.push_back(variants_.Normalize(c));
      }
    }
    return out;
  };
  const std::u32string original_kanji = kanji(original);
  const std::u32string chosen_kanji = kanji(chosen);
  if (IsSubsequence(original_kanji, chosen_kanji) ||
      IsSubsequence(chosen_kanji, original_kanji)) {
    // Kana alone cannot tell the same word from another (感じ / かんじ and
    // 漢字): the trigger does (§6).
    return Classified{LearnedKind::kOrthographic,
                      IsAllKana(original) || IsAllKana(chosen)};
  }

  // 4. Any other.
  return Classified{LearnedKind::kHomophone, /*triggered=*/true};
}

std::optional<Classified> Classifier::ClassifyForm(
    absl::string_view reading, absl::string_view surface) const {
  const size_t reading_chars = strings::Utf8ToUtf32(reading).size();
  if (reading_chars < kMinReadingChars || reading_chars > kMaxReadingChars) {
    return std::nullopt;
  }
  if (IsDigitsOrAscii(surface)) return std::nullopt;
  // Not triggered: zenz writes this text already; only its width is learned.
  return Classified{LearnedKind::kOrthographic, /*triggered=*/false};
}

std::optional<uint16_t> LookupLid(
    const dictionary::DictionaryInterface& dictionary,
    absl::string_view reading, absl::string_view surface) {
  class Callback : public dictionary::DictionaryInterface::Callback {
   public:
    explicit Callback(absl::string_view surface) : surface_(surface) {}
    ResultType OnToken(absl::string_view, absl::string_view,
                       dictionary::Token token) override {
      if (token.value == surface_ &&
          (!lid_.has_value() || token.cost < cost_)) {
        lid_ = token.lid;
        cost_ = token.cost;
      }
      return TRAVERSE_CONTINUE;
    }
    std::optional<uint16_t> lid() const { return lid_; }

   private:
    absl::string_view surface_;
    std::optional<uint16_t> lid_;
    int cost_ = 0;
  };
  Callback callback(surface);
  dictionary.LookupExact(reading, &callback);
  return callback.lid();
}

}  // namespace mozc::zen
