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

#ifndef MOZC_ZEN_LEARNING_CORRECTION_DETECTOR_H_
#define MOZC_ZEN_LEARNING_CORRECTION_DETECTOR_H_

// The detection of docs/design_doc/zenz_learning.md §2: the corrections a
// commit makes to what zenz showed. The one place these rules live.

#include <vector>

#include "dictionary/dictionary_interface.h"
#include "engine/commit_record.h"
#include "zen/learning/learned_store.h"

namespace mozc::zen {

// The corrections of `record` (§2), in the order of its committed spans.
// Each committed span that is chosen (CommitRecord::Committed::chosen) is
// compared with the part of what was shown over the same reading (S0 cut
// at the committed spans' boundaries by reading_alignment's AlignToSpans):
//  - nothing where it cannot be cut there (a character of S0 across a
//    boundary), nor where a character of that part is not the model's.
//    But where several characters of S0 (自動化な漢字変換 of じどう|
//    かなかんじ|へんかん) have the boundaries of spans the user chose
//    (all of them) inside, the spans are one: the part of them that is the
//    same as S0 at the start and the end (自動, 変換) is left out for the
//    context, the rest (化な漢字 > かな漢字) is the correction; so it is
//    where one chosen span covers several pieces of S0 (ライブ|かなかんじ|
//    変換 chosen as かな漢字変換: かなかんじ > かな漢字). A reading
//    the confidence gate left as it is (shown = reading) is the model's
//    (Correction::unconverted);
//  - a correction where the surfaces differ: the longest run of function
//    words (zenz::IsFunctionWordsOnly) both end with that the reading ends
//    with too is dropped (機会を / 機械を: きかい, 機会 -> 機械) where a
//    word is left (the rest of the reading with the rest of one of the
//    surfaces is in `dictionary`, LookupLid) and the whole is not (with
//    either surface: 全て keeps its て), each
//    side keeping a character; okurigana stay (聞く -> 聴く), and nothing
//    is dropped at the start;
//  - its context: left and left2 the surfaces committed before it (before
//    the first span, the record's history where the preceding text ends
//    with it, else none); right the reading of the function words dropped
//    and of what follows (the spans after it, then the record's following
//    one), as far as the context reaches (12 characters).
// `dictionary`: Mozc's (the system and the user dictionary). The POS (lid)
// is left to the recording. A pure function of `record` and the
// dictionary.
std::vector<Correction> DetectCorrections(
    const engine::CommitRecord& record,
    const dictionary::DictionaryInterface& dictionary);

}  // namespace mozc::zen

#endif  // MOZC_ZEN_LEARNING_CORRECTION_DETECTOR_H_
