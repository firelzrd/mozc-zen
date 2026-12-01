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


#ifndef MOZC_ZEN_ZEN_PROFILE_H_
#define MOZC_ZEN_ZEN_PROFILE_H_

#include <string>

namespace mozc {
namespace zen {

// Prepares Mozc Zen's profile `zen_dir` next to Mozc's `mozc_dir`, whose
// files are never touched:
// - first run: config1.db and user_dictionary.db start as copies of Mozc's;
// - after 1.0.0, which linked the profile's user_dictionary.db to Mozc's on
//   every start, that link becomes a copy of the file it points to; any
//   other link is the user's (e.g. to share Mozc's) and is kept;
// - after 1.0.0 and 1.1.0 (unless `version` is the recorded one), the
//   profile's config1.db with auto_commit_chars at their default, 80, gets
//   the current default (any other value is the user's and is kept);
// - `zen_dir`/last_version records the version (`version`) that ran, once
//   the migrations have succeeded (a failed one is tried again next time).
// Returns false if a migration failed.
bool PrepareProfile(const std::string& mozc_dir, const std::string& zen_dir,
                    const std::string& version);

// The version recorded by PrepareProfile(); empty before (1.0.0 recorded
// nothing).
std::string LastVersion(const std::string& zen_dir);

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ZEN_PROFILE_H_
