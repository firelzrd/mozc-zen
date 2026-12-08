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

#ifndef MOZC_ENGINE_COMMIT_RECORD_H_
#define MOZC_ENGINE_COMMIT_RECORD_H_

// A commit as zenz's learning takes it (docs/design_doc/zenz_learning.md §2,
// "確定の記録"): what was shown before the user changed it (S0), what was
// committed (S1), and the context. Both ways of committing (a conversion,
// the live editor's blocks) make one and hand it to the supplemental model
// (SupplementalModelInterface::Learn) before Mozc's learning takes the same
// commit (Converter::FinishConversion).

#include <cstddef>
#include <string>
#include <vector>

#include "live/live_editor.h"
#include "zen/form/form_layer.h"
#include "zenz/applied_unit.h"

namespace mozc::engine {

struct CommitRecord {
  enum class Source {
    kSpace,       // a conversion (Space, also under live conversion)
    kLiveEditor,  // the live editor's blocks
  };
  // A span of what was shown: its reading and surface, and who wrote each
  // character of the surface.
  struct Shown {
    std::string reading;
    std::string surface;
    // One per character of `surface`. Of another length (e.g. empty): none
    // was the model's (live::Writer::kOther).
    std::vector<live::Writer> writer;
    // What a learned surface wrote each character of `surface` by (null:
    // none did; zenz::AppliedUnit). Of another length (e.g. empty): none.
    std::vector<zenz::AppliedRef> applied;
    // Which characters of `surface` are in the variant width (full-width
    // ASCII, half-width katakana) once the record is canonical
    // (CanonicalizeForLearning); empty before.
    zen::form::FormRecord forms;
  };
  // A span of what was committed: a segment or a block.
  struct Committed {
    std::string reading;
    std::string surface;
    // Fixed by the user, to be compared with what was shown (the live
    // editor's blocks the machine converted again are not).
    bool chosen = true;
    // As Shown::forms, for `surface`.
    zen::form::FormRecord forms;
  };

  Source source = Source::kSpace;
  // S0: the sentence shown before it was changed, with its reading, which
  // may start before what is committed now (the first part committed
  // before).
  std::vector<Shown> shown;
  // Where the committed spans start in the reading of `shown`, in
  // characters.
  size_t shown_offset = 0;
  // S1: the spans committed, in order.
  std::vector<Committed> committed;
  // The reading of the span after the committed ones (the next segment or
  // block); empty: none.
  std::string following;
  // The surfaces of the last spans committed before (Mozc's history
  // segments), oldest first; at most two.
  std::vector<std::string> history;
  // The text before the input (the client's): `history` is the context only
  // where this ends with it.
  std::string preceding_text;
};

}  // namespace mozc::engine

#endif  // MOZC_ENGINE_COMMIT_RECORD_H_
