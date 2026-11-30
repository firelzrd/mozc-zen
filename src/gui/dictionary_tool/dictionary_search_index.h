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

#ifndef MOZC_GUI_DICTIONARY_TOOL_DICTIONARY_SEARCH_INDEX_H_
#define MOZC_GUI_DICTIONARY_TOOL_DICTIONARY_SEARCH_INDEX_H_

#include <cstddef>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"

namespace mozc {
namespace gui {

// Normalizes text for the dictionary tool's search, so that a keyword
// matches regardless of hiragana / katakana, full-width / half-width and
// ASCII case: half-width katakana becomes full-width, katakana becomes
// hiragana, full-width ASCII becomes half-width and ASCII becomes lower case.
std::string NormalizeForDictionarySearch(absl::string_view text);

// The normalized reading, word and comment of each entry of a dictionary,
// for the incremental search of the dictionary tool. Entries are numbered in
// the order they are added (the rows of the dictionary).
class DictionarySearchIndex {
 public:
  // Adds the next entry.
  void Add(absl::string_view reading, absl::string_view word,
           absl::string_view comment);

  // The number of entries.
  size_t size() const { return starts_.size(); }

  // Whether some entry matches: its reading, word or comment contains
  // `keyword`, which is normalized (NormalizeForDictionarySearch). An empty
  // keyword matches every entry.
  bool ContainsMatch(absl::string_view keyword) const;

  // Whether each entry matches, by its number.
  std::vector<bool> Match(absl::string_view keyword) const;

 private:
  // Calls `found` with the number of each matching entry, in order, until it
  // returns false.
  template <typename F>
  void ForEachMatch(absl::string_view keyword, F found) const;

  // The normalized fields of all the entries, each followed by '\0' (which a
  // keyword cannot contain, so a match never spans two fields).
  std::string text_;
  // Where each entry starts in `text_`.
  std::vector<size_t> starts_;
};

}  // namespace gui
}  // namespace mozc

#endif  // MOZC_GUI_DICTIONARY_TOOL_DICTIONARY_SEARCH_INDEX_H_
