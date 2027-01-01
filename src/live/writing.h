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

// How a writing looks, the one definition of "the same writing" for every
// candidate list (docs/design_doc/candidate_lists.md §8, L3): the lists while
// typing, of Space and Tab, and a block's menu.

#ifndef MOZC_LIVE_WRITING_H_
#define MOZC_LIVE_WRITING_H_

#include <string>

#include "absl/strings/str_replace.h"
#include "absl/strings/string_view.h"

namespace mozc::live {

// `value` as it looks: without U+FE0E (VARIATION SELECTOR-15, text
// presentation), which the model may write after a symbol ("↑" U+FE0E) and
// which changes nothing there. U+FE0F (emoji presentation) does, and stays.
inline std::string AsItLooks(absl::string_view value) {
  return absl::StrReplaceAll(value, {{"\xEF\xB8\x8E", ""}});
}

// Whether two writings look the same: either can be committed for the
// other, and a list shows one of them.
inline bool SameWriting(absl::string_view a, absl::string_view b) {
  return a == b || AsItLooks(a) == AsItLooks(b);
}

}  // namespace mozc::live

#endif  // MOZC_LIVE_WRITING_H_
