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

#ifndef MOZC_DICTIONARY_USER_DICTIONARY_SELECTION_H_
#define MOZC_DICTIONARY_USER_DICTIONARY_SELECTION_H_

#include <cstdint>
#include <string>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/strings/string_view.h"

namespace mozc {
namespace dictionary {

// The user dictionaries (UserDictionary.id) unchecked in the dictionary tool:
// conversion uses neither their words nor their suppression words. The
// selection belongs to the profile and stays out of the dictionary file, whose
// format is Mozc's (the file may also be a link to one shared with others).
//
// File format: one decimal id per line; '#' starts a comment; blank and
// malformed lines are ignored. A missing file means that nothing is disabled.

// Returns <profile dir>/disabled_user_dictionaries.
std::string GetDisabledUserDictionariesFileName();

// Parses the content of the file.
absl::flat_hash_set<uint64_t> ParseDisabledUserDictionaryIds(
    absl::string_view content);

// Returns the content of the file for `ids` (sorted, after a comment).
std::string SerializeDisabledUserDictionaryIds(
    const absl::flat_hash_set<uint64_t>& ids);

// Reads the file; returns an empty set when it is missing or unreadable.
absl::flat_hash_set<uint64_t> ReadDisabledUserDictionaryIds(
    absl::string_view filename);

// Writes the file atomically (a temporary file renamed over it).
absl::Status WriteDisabledUserDictionaryIds(
    absl::string_view filename, const absl::flat_hash_set<uint64_t>& ids);

}  // namespace dictionary
}  // namespace mozc

#endif  // MOZC_DICTIONARY_USER_DICTIONARY_SELECTION_H_
