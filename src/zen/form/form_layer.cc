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

#include "zen/form/form_layer.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/types/span.h"

// Stubs of the API (docs/design_doc/form_layer.md §11, step 2): they compile
// and do nothing, so the tests of form_layer_test.cc, which are disabled
// ("fails today"), fail when they are switched on. The implementation replaces
// this file.

namespace mozc::zen::form {

Width CanonicalWidth(FormGroup) { return Width::kHalf; }

FormGroup GroupOf(char32_t) { return FormGroup::kNone; }

std::optional<CanonicalText> CanonicalText::FromStored(std::string text) {
  return CanonicalText(std::move(text));
}

size_t CanonicalText::size() const { return text_.size(); }

FormRecord FormRecord::FromRuns(std::vector<Run> runs) {
  FormRecord record;
  record.runs_ = std::move(runs);
  return record;
}

bool FormRecord::IsVariantAt(size_t) const { return false; }

FormRecord FormRecord::Splice(size_t, size_t, size_t) const { return *this; }

FormRecord FormRecord::Slice(size_t, size_t) const { return *this; }

PositionMap::Canon PositionMap::ToCanonical(size_t ime_pos) const {
  return {ime_pos, false};
}

size_t PositionMap::ToIme(size_t canon_pos) const { return canon_pos; }

Folded Canonicalize(std::string_view ime) {
  Folded folded;
  folded.text = CanonicalText(std::string(ime));
  return folded;
}

std::string Render(const CanonicalText& text, const FormRecord&) {
  return text.str();
}

FormRecord ResolveForms(const CanonicalText&, Stage, const FormRules&,
                        const LastForms&, absl::Span<const ExplicitForm>) {
  return FormRecord();
}

}  // namespace mozc::zen::form
