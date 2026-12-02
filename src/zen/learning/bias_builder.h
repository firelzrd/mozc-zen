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

#ifndef MOZC_ZEN_LEARNING_BIAS_BUILDER_H_
#define MOZC_ZEN_LEARNING_BIAS_BUILDER_H_

// The table zenz decodes with (docs/design_doc/zenz_learning.md §1 ④,
// §7): the corrections learned (LearnedStore) and the user dictionary's
// words, which are not stored but taken from the dictionary each time.

#include <vector>

#include "dictionary/dictionary_interface.h"
#include "dictionary/pos_matcher.h"
#include "zenz/learned_bias.h"

namespace mozc::zen {

// The user dictionary's words as entries (§3): kName for a proper noun
// (PosMatcher::IsUniqueNoun), else kDictionary; no original, not
// triggered, no context. The words conversion uses: those LookupExact
// gives (UserDictionaryInterface::GetWords; no suggestion-only words), but
// not those a suppression word suppresses, nor those of low priority
// (§7.5); those of high priority are forced (LearnedEntry::forced). One
// entry per reading and surface (kName if any of its tokens is a proper
// noun, forced if any is of high priority), in the dictionary's order.
std::vector<zenz::LearnedEntry> UserDictionaryEntries(
    const dictionary::UserDictionaryInterface& user_dictionary,
    dictionary::PosMatcher pos_matcher);

}  // namespace mozc::zen

#endif  // MOZC_ZEN_LEARNING_BIAS_BUILDER_H_
