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

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "zenz/applied_unit.h"

namespace mozc::zenz {

struct AlignedSpan {
  std::string key;    // reading (hiragana)
  std::string value;  // surface
  // Of a conversion by the model, the characters of `value` it did not
  // write itself (docs/design_doc/zenz_learning.md §2: kana appended to its
  // last result, a user dictionary word put back, ...), one per character;
  // empty: none. AlignToSpans leaves it empty.
  std::vector<bool> unwritten;
  // Spoken text (or a completion) shown as it is: nothing replaces it (no
  // user word put back, no suppression word dropped; voice_segments.md V6).
  bool fixed = false;
  // Written by a learned surface the bias started (LearnedBias::Tracker::
  // Applied): its confidence is not the model's to judge (§6).
  // AlignToSpans leaves it false.
  bool learned = false;
  // What wrote each character of `value` where `learned` (null where the
  // model did), one per character; empty: none. AlignToSpans leaves it
  // empty.
  std::vector<AppliedRef> applied;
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

// Whether an output written so far can still become a conversion of
// `reading` that AlignToSpans accepts, for decoding: by its rules kana,
// punctuation and brackets must match the reading, a Latin run consumes
// reading as a whole (a run not finished yet can end at any position its
// length allows so far), other characters consume 1 to 6 reading
// characters. Sentence punctuation that was not typed (。、！？!?.,) is also
// accepted at the end, where the caller strips it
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
  // as in AlignToSpans: "Wi" pinned, then "-Fi"). Choose reads the output
  // as ending there.
  bool Restrict(absl::Span<const size_t> ends);

  // The next token of a decoder that keeps its output alignable, given the
  // texts of the most probable tokens, most probable first (std::nullopt
  // for the end of the output, an empty text for a token that leaves a
  // character incomplete): the first one if it can be appended. Otherwise
  // the end (-1) if the output already covers the reading with at most
  // three reading characters per character, and none for a typed symbol
  // (the model runs on past the reading: "の自社制作" and then "の" for
  // "のじしゃせいさく"); else the most probable of the others that is the
  // end or continues the output, read that way, with kana or typed
  // punctuation, which stand for the reading itself (none where the output
  // cannot be read that way: the model has gone astray, e.g. xsmall's
  // "総称" for "））ノコウカン（ソウ"); -1 if none does.
  // Ending the output short of the reading would leave the rest of the
  // reading to the characters written so far, which can stretch over up to
  // six reading characters each: for "がからのときに" the model writes
  // "が辛" and then "い" (99.9%, 辛い), and "が辛" aligns with 辛 for
  // からのときに; the next best, "の", goes on to "が辛の時に". Kanji are no
  // replacement: they stretch the same way.
  int Choose(absl::Span<const std::optional<std::string>> texts) const;

 private:
  struct State {
    std::vector<bool> reach;  // reading positions the output can end at
    // Positions before trailing punctuation that was not typed.
    std::vector<bool> trail;
    // Characters of the Latin run the output ends with (0: none).
    size_t run = 0;
    // The output ends with a half-width kana (a mark of voicing may follow).
    bool half_kana = false;
    bool Empty() const;
  };
  // `natural`: at most three reading characters per character, and no
  // typed symbol for anything but itself.
  State Step(const State& from, absl::string_view text, bool natural) const;

  std::vector<char32_t> reading_;
  State state_;
  // As state_, naturally (Step).
  State natural_;
};

// Whether a kanji run `value` can be read as `key` (hiragana).
using ReadsAs = std::function<bool(absl::string_view value,
                                   absl::string_view key)>;

// Whether `pieces` (the spans AlignToSpans made of a conversion) read as
// their keys, for a model that sometimes writes past the reading
// ("きしゅ" -> 機種機, "こうこう" -> 高校高校, where each extra kanji takes one
// reading character in the alignment). Only a run of two or more kanji that
// takes at most 1.25 reading characters per kanji is looked at (a word
// takes 1.5 or more, 時間 for じかん), and `reads_as` must accept it with its
// key. Without `reads_as` everything passes.
bool ReadsAsKeys(absl::Span<const AlignedSpan> pieces,
                 const ReadsAs& reads_as);

// Whether `surface` reads as `reading` as a whole: ReadsAsKeys of the one
// span AlignToSpans makes of it. True where it cannot be aligned (that is
// for others to judge) or without `reads_as`. For a surface that is not
// the model's output (a learned correction, zenz_learning.md §2).
bool SurfaceReadsAsReading(absl::string_view reading,
                           absl::string_view surface,
                           const ReadsAs& reads_as);

// Returns `value` with each punctuation / bracket character written in the
// width it has in `reference` (e.g. "か?" with reference "か？" -> "か？").
// Characters that do not occur in `reference` are kept.
std::string MatchSymbolForms(absl::string_view value,
                             absl::string_view reference);

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_READING_ALIGNMENT_H_
