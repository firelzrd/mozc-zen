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

#ifndef MOZC_ZENZ_READING_ALIGNMENT_H_
#define MOZC_ZENZ_READING_ALIGNMENT_H_

#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"

namespace mozc::zenz {

struct AlignedSpan {
  std::string key;    // reading (hiragana)
  std::string value;  // surface
  // Of a conversion by the model, the characters of `value` it did not
  // write itself (docs/design_doc/zenz_learning.md §2: kana appended to its
  // last result, a user dictionary word put back, ...), one per character;
  // empty: none. AlignToSpans leaves it empty.
  std::vector<bool> unwritten;
};

// Splits `value`, a conversion of `reading`, into pieces corresponding to
// consecutive spans of the reading (`span_keys` concatenated must equal
// `reading`). Kana in `value` must match the reading (katakana is compared as
// hiragana), any character equal to the reading character up to full/half
// width matches it (and takes the reading's width in the result), a run of
// Latin letters and digits stands for its reading as one unit (a run of n
// characters consumes ceil(n / 3) to 6n reading characters: "Claude" for
// くらうど), and other characters (kanji, ...) consume 1 to 6 reading
// characters (the rules in reading_alignment.cc).
// When a span boundary falls inside such a run, the span is merged with the
// next one, so the result may have fewer spans than `span_keys`.
// Returns std::nullopt if `value` cannot be aligned to `reading`.
std::optional<std::vector<AlignedSpan>> AlignToSpans(
    absl::string_view reading, absl::string_view value,
    absl::Span<const std::string> span_keys);

// Whether all of `text` (not empty) is punctuation or brackets, which in
// AlignToSpans only stand for themselves.
bool IsPunctuationOrBrackets(absl::string_view text);

// Whether an output written so far can still become a conversion of
// `reading` that AlignToSpans accepts, for decoding: by its rules kana,
// punctuation and brackets must match the reading, a Latin run consumes
// reading as a whole (a run not finished yet can end at any position its
// length allows so far), other characters consume 1 to 6 reading characters. Sentence punctuation that was not typed
// (。、！？!?.,) is also accepted at the end, where the caller strips it
// (ZenzSupplementalModel's StripAddedPunctuation). Whether the output covers
// the whole reading is not checked.
class ReadingPrefix {
 public:
  explicit ReadingPrefix(absl::string_view reading);

  // Whether `text` (whole characters) can be appended.
  bool CanAppend(absl::string_view text) const;
  // Appends `text`; afterwards CanAppend("") is false if it could not be.
  void Append(absl::string_view text);
  // The reading positions (in characters) the output so far can end at.
  std::vector<size_t> Ends() const;
  // Keeps only the positions in `ends` the output can end at (and drops
  // the trailing punctuation state); false, and unchanged, if there is none.
  // The Latin run the output ends with goes on (a property of the output,
  // as in AlignToSpans: "Wi" pinned, then "-Fi").
  bool Restrict(absl::Span<const size_t> ends);

 private:
  struct State {
    std::vector<bool> reach;  // reading positions the output can end at
    // Positions before trailing punctuation that was not typed.
    std::vector<bool> trail;
    // Characters of the Latin run the output ends with (0: none).
    size_t run = 0;
    bool Empty() const;
  };
  State Step(const State& from, absl::string_view text) const;

  std::vector<char32_t> reading_;
  State state_;
};

// Returns `value` with each punctuation / bracket character written in the
// width it has in `reference` (e.g. "か?" with reference "か？" -> "か？").
// Characters that do not occur in `reference` are kept.
std::string MatchSymbolForms(absl::string_view value,
                             absl::string_view reference);

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_READING_ALIGNMENT_H_
