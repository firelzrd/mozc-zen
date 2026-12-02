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

#include "zen/learning/bias_builder.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/pos_matcher.h"
#include "zenz/learned_bias.h"

namespace mozc::zen {

std::vector<zenz::LearnedEntry> UserDictionaryEntries(
    const dictionary::UserDictionaryInterface& user_dictionary,
    dictionary::PosMatcher pos_matcher) {
  std::vector<zenz::LearnedEntry> entries;
  // (reading, surface) -> its entry.
  absl::flat_hash_map<std::pair<std::string, std::string>, size_t> index;
  const bool suppression = user_dictionary.HasSuppressedEntries();
  for (dictionary::Token& word : user_dictionary.GetWords()) {
    if (suppression &&
        user_dictionary.IsSuppressedEntry(word.key, word.value)) {
      continue;
    }
    // Low priority (§7.5): not pushed.
    if (word.attributes & dictionary::Token::USER_PRIORITY_LOW) continue;
    const bool forced = word.attributes & dictionary::Token::USER_PRIORITY_HIGH;
    const zenz::LearnedKind kind = pos_matcher.IsUniqueNoun(word.lid)
                                       ? zenz::LearnedKind::kName
                                       : zenz::LearnedKind::kDictionary;
    const auto [it, added] =
        index.try_emplace(std::make_pair(word.key, word.value), entries.size());
    if (!added) {
      if (kind == zenz::LearnedKind::kName) entries[it->second].kind = kind;
      entries[it->second].forced |= forced;
      continue;
    }
    zenz::LearnedEntry& entry = entries.emplace_back();
    entry.reading = std::move(word.key);
    entry.surface = std::move(word.value);
    entry.kind = kind;
    entry.forced = forced;
  }
  return entries;
}

}  // namespace mozc::zen
