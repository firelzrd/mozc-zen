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

#include "engine/commit_record_forms.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "zen/form/form_layer.h"

namespace mozc::engine {
namespace {

// The reading as Zen sees it. Where the canonical text would be of another
// length (it is not, for a reading: hiragana and ASCII) it is left as it is,
// so that the positions of the record stay true.
std::string CanonicalReading(const std::string& reading) {
  const zen::form::Folded folded = zen::form::Canonicalize(reading);
  if (folded.positions.canonical_size() != folded.positions.ime_size()) {
    return reading;
  }
  return folded.text.str();
}

std::string CanonicalText(const std::string& text) {
  return zen::form::Canonicalize(text).text.str();
}

// One element per canonical character, from the element of the character
// where it starts in the surface. An array of another length (none) is
// left as it is.
template <typename T>
std::vector<T> Remap(const std::vector<T>& values,
                     const zen::form::PositionMap& map) {
  if (values.size() != map.ime_size() ||
      map.canonical_size() == map.ime_size()) {
    return values;
  }
  std::vector<T> out;
  out.reserve(map.canonical_size());
  for (size_t i = 0; i < map.canonical_size(); ++i) {
    out.push_back(values[map.ToIme(i)]);
  }
  return out;
}

}  // namespace

void CanonicalizeForLearning(CommitRecord* record) {
  for (CommitRecord::Shown& shown : record->shown) {
    shown.reading = CanonicalReading(shown.reading);
    zen::form::Folded folded = zen::form::Canonicalize(shown.surface);
    shown.writer = Remap(shown.writer, folded.positions);
    shown.applied = Remap(shown.applied, folded.positions);
    shown.surface = folded.text.str();
    shown.forms = std::move(folded.forms);
  }
  for (CommitRecord::Committed& committed : record->committed) {
    committed.reading = CanonicalReading(committed.reading);
    zen::form::Folded folded = zen::form::Canonicalize(committed.surface);
    committed.surface = folded.text.str();
    committed.forms = std::move(folded.forms);
  }
  record->following = CanonicalReading(record->following);
  for (std::string& surface : record->history) surface = CanonicalText(surface);
  record->preceding_text = CanonicalText(record->preceding_text);
}

}  // namespace mozc::engine
