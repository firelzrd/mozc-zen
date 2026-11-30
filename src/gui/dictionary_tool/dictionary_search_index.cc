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

#include "gui/dictionary_tool/dictionary_search_index.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/string_view.h"
#include "base/strings/japanese.h"

namespace mozc {
namespace gui {

std::string NormalizeForDictionarySearch(absl::string_view text) {
  std::string result = japanese::KatakanaToHiragana(
      japanese::HalfWidthKatakanaToFullWidthKatakana(text));
  result = japanese::FullWidthAsciiToHalfWidthAscii(result);
  absl::AsciiStrToLower(&result);
  return result;
}

void DictionarySearchIndex::Add(absl::string_view reading,
                                absl::string_view word,
                                absl::string_view comment) {
  starts_.push_back(text_.size());
  for (const absl::string_view field : {reading, word, comment}) {
    text_ += NormalizeForDictionarySearch(field);
    text_ += '\0';
  }
}

template <typename F>
void DictionarySearchIndex::ForEachMatch(absl::string_view keyword,
                                         F found) const {
  if (keyword.empty()) {
    for (size_t i = 0; i < starts_.size(); ++i) {
      if (!found(i)) {
        return;
      }
    }
    return;
  }
  if (keyword.find('\0') != absl::string_view::npos) {
    return;
  }
  const std::boyer_moore_horspool_searcher searcher(keyword.begin(),
                                                    keyword.end());
  auto it = text_.begin();
  while (true) {
    it = std::search(it, text_.end(), searcher);
    if (it == text_.end()) {
      return;
    }
    const size_t pos = it - text_.begin();
    // The entry that starts last at or before `pos`.
    const size_t entry =
        std::upper_bound(starts_.begin(), starts_.end(), pos) -
        starts_.begin() - 1;
    if (!found(entry) || entry + 1 >= starts_.size()) {
      return;
    }
    // Goes on from the next entry.
    it = text_.begin() + starts_[entry + 1];
  }
}

bool DictionarySearchIndex::ContainsMatch(absl::string_view keyword) const {
  bool matched = false;
  ForEachMatch(keyword, [&matched](size_t) {
    matched = true;
    return false;
  });
  return matched;
}

std::vector<bool> DictionarySearchIndex::Match(
    absl::string_view keyword) const {
  std::vector<bool> result(starts_.size(), false);
  ForEachMatch(keyword, [&result](size_t entry) {
    result[entry] = true;
    return true;
  });
  return result;
}

}  // namespace gui
}  // namespace mozc
