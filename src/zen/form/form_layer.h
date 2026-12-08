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

#ifndef MOZC_ZEN_FORM_FORM_LAYER_H_
#define MOZC_ZEN_FORM_FORM_LAYER_H_

// The form layer of docs/design_doc/form_layer.md: a reversible layer between
// the IME and Zen (zenz, learning, prediction). The IME's string is split into
// a canonical text (width pairs folded: ASCII half-width, katakana full-width)
// and a form record (which characters are in the other width). Zen sees only
// the canonical text; Render puts the forms back.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/types/span.h"

namespace mozc::zen::form {

class CanonicalText;
struct Folded;

// The characters that are folded together by a width pair are in one group
// (the groups of config/character_form_manager.cc).
enum class FormGroup : uint8_t {
  kNone,  // kanji, hiragana, anything without a width pair
  kKatakana,
  kAlphabet,
  kDigit,
  kBrackets,         // (){}[]
  kDotComma,         // .,
  kJapanesePunct,    // 。、
  kJapaneseMarks,    // ・「」
  kQuotes,           // "'
  kColonSemicolon,   // :;
  kSymbols,          // #%&@$^_|`\ (and the rest of ASCII punctuation)
  kTilde,            // ~
  kMath,             // <>=+-/*
  kQuestionExclaim,  // ?!
  kSpace,
};

// Which of the two widths of a group is the canonical one: ASCII-like groups
// are canonical in half-width, the katakana-like ones (kKatakana,
// kJapanesePunct, kJapaneseMarks) in full-width.
enum class Width : uint8_t { kHalf, kFull };
Width CanonicalWidth(FormGroup group);

// The group of one canonical character (kNone if it has no width pair).
FormGroup GroupOf(char32_t canonical);

// A text in which no character of a width pair is in its variant form.
// It can only be made by the layer (Canonicalize), or checked on loading
// (FromStored), so Zen's functions that take it cannot be given a raw string.
class CanonicalText {
 public:
  CanonicalText() = default;

  // The text as stored in a file. nullopt if it contains a variant character
  // (a full-width ASCII, a half-width katakana, ...).
  static std::optional<CanonicalText> FromStored(std::string text);

  const std::string& str() const { return text_; }
  // The length in code points.
  size_t size() const;
  bool empty() const { return text_.empty(); }

  friend bool operator==(const CanonicalText& a, const CanonicalText& b) {
    return a.text_ == b.text_;
  }
  friend bool operator!=(const CanonicalText& a, const CanonicalText& b) {
    return !(a == b);
  }

 private:
  friend Folded Canonicalize(std::string_view ime);
  explicit CanonicalText(std::string text) : text_(std::move(text)) {}

  std::string text_;
};

// Which characters of a canonical text are in their variant form (full-width
// ASCII, half-width katakana). Runs [begin, end) in code points, in order, not
// overlapping, not adjacent.
class FormRecord {
 public:
  struct Run {
    size_t begin = 0;
    size_t end = 0;
    friend bool operator==(const Run& a, const Run& b) {
      return a.begin == b.begin && a.end == b.end;
    }
  };

  FormRecord() = default;
  // Sorts, merges and drops empty runs.
  static FormRecord FromRuns(std::vector<Run> runs);

  const std::vector<Run>& runs() const { return runs_; }
  bool empty() const { return runs_.empty(); }
  bool IsVariantAt(size_t pos) const;

  // Zen replaced the canonical characters [begin, end) by new_len characters.
  // Inside one run: the new characters keep its form. Anything else: they are
  // not variants. The runs after the range move.
  FormRecord Splice(size_t begin, size_t end, size_t new_len) const;

  // The part [begin, end), moved to start at 0.
  FormRecord Slice(size_t begin, size_t end) const;

  friend bool operator==(const FormRecord& a, const FormRecord& b) {
    return a.runs_ == b.runs_;
  }
  friend bool operator!=(const FormRecord& a, const FormRecord& b) {
    return !(a == b);
  }

 private:
  std::vector<Run> runs_;
};

// Positions of the IME's string and of its canonical text, in code points.
// A half-width voiced kana (ﾋﾟ) is two IME characters and one canonical one.
class PositionMap {
 public:
  struct Canon {
    size_t pos = 0;
    // The IME position is in the middle of one canonical character (between
    // ﾋ and ﾟ): not a place to cut.
    bool inside = false;
  };

  PositionMap() = default;
  // ime_starts[i] is the IME position where canonical character i starts.
  PositionMap(std::vector<size_t> ime_starts, size_t ime_size)
      : ime_starts_(std::move(ime_starts)), ime_size_(ime_size) {}

  Canon ToCanonical(size_t ime_pos) const;
  // canon_pos == canonical size gives the IME's length.
  size_t ToIme(size_t canon_pos) const;
  size_t canonical_size() const { return ime_starts_.size(); }
  size_t ime_size() const { return ime_size_; }

 private:
  std::vector<size_t> ime_starts_;
  size_t ime_size_ = 0;
};

struct Folded {
  CanonicalText text;
  FormRecord forms;
  PositionMap positions;
};

// IME string -> (canonical text, forms, positions).
Folded Canonicalize(std::string_view ime);

// The inverse of Canonicalize, a pure function:
// Render(Canonicalize(x).text, Canonicalize(x).forms) == x for every x, and
// Canonicalize(Render(c, r)) gives (c, r) back for every valid record.
std::string Render(const CanonicalText& text, const FormRecord& forms);

// config.character_form_rules: for each group, the form of what is typed
// (変換前文字列) and of what is converted (変換中文字列).
enum class FormRule : uint8_t { kFull, kHalf, kLast };
struct GroupRule {
  FormRule preedit = FormRule::kFull;
  FormRule conversion = FormRule::kFull;
};
class FormRules {
 public:
  GroupRule Get(FormGroup group) const {
    return rules_[static_cast<size_t>(group)];
  }
  void Set(FormGroup group, GroupRule rule) {
    rules_[static_cast<size_t>(group)] = rule;
  }

 private:
  std::array<GroupRule, 15> rules_{};
};

// "Last form" of each group, kept by the layer (updated by the user's explicit
// choices only).
class LastForms {
 public:
  // The forms before the user has chosen any: what the live display shows
  // today (digits and Latin letters half-width, symbols and punctuation
  // full-width, as typed with the default settings).
  LastForms();

  Width Get(FormGroup group) const {
    return forms_[static_cast<size_t>(group)];
  }
  void Set(FormGroup group, Width width) {
    forms_[static_cast<size_t>(group)] = width;
  }

 private:
  std::array<Width, 15> forms_{};
};

// The form record that puts the variant form on each character of `text`
// that has one and is in one of `groups` (F8: half-width katakana is the
// variant of the katakana, the Japanese punctuation and marks).
FormRecord VariantFormsOf(const CanonicalText& text,
                          absl::Span<const FormGroup> groups);

enum class Stage : uint8_t { kPreedit, kConversion };

// The user chose the forms of the canonical characters [begin, end): inside
// that window `forms` is the record; outside it has no effect.
struct ExplicitForm {
  size_t begin = 0;
  size_t end = 0;
  FormRecord forms;
};

// Decides the forms: the user's explicit choice (in its window), then the
// group's rule of the stage, then the last form.
FormRecord ResolveForms(const CanonicalText& text, Stage stage,
                        const FormRules& rules, const LastForms& last,
                        absl::Span<const ExplicitForm> explicit_forms);

// The two forms of a candidate of the Space list: the one the settings give
// (conversion stage) and the other width of every character that has one.
// nullopt: nothing in the text has another width.
struct FormAlternatives {
  std::string primary;
  std::string secondary;
};
std::optional<FormAlternatives> Alternatives(const CanonicalText& text,
                                             const FormRules& rules,
                                             const LastForms& last);

}  // namespace mozc::zen::form

#endif  // MOZC_ZEN_FORM_FORM_LAYER_H_
