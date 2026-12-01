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

#ifndef MOZC_ZENZ_ZENZ_LIMITS_H_
#define MOZC_ZENZ_ZENZ_LIMITS_H_

#include "absl/strings/string_view.h"

namespace mozc::zenz {

// The sizes every zenz request is kept within, so that its positions fit
// the model (GPT-2: 1024 learned positions) and the key/value cache can
// never run out (ZenzModel sizes it from them and refuses a request that
// would not fit; the session commits early enough that typing stays
// within them).
//
// Tokens are counted with the zenz vocabulary: every character is 1 to
// (its UTF-8 bytes) tokens, and the prompt tags (U+EE00 ..) 3 each.

// The reading of the composition, as ReadingWeight counts it (an upper
// bound of its tokens and of its characters).
inline constexpr int kMaxReadingWeight = 120;
// The left and right context, in tokens (ZenzModel cuts them to these).
inline constexpr int kMaxLeftContextTokens = 48;
inline constexpr int kMaxRightContextTokens = 24;
// Prompt tags: left context, right context, input, output.
inline constexpr int kPromptTagTokens = 4 * 3;
// A conversion outputs at most 2 R + 8 tokens for R reading characters.
inline constexpr int MaxOutputTokens(int reading_chars) {
  return 2 * reading_chars + 8;
}
// The positions of one sequence: a prompt and its output.
inline constexpr int kMaxPositions =
    kPromptTagTokens + kMaxLeftContextTokens + kMaxRightContextTokens +
    kMaxReadingWeight + MaxOutputTokens(kMaxReadingWeight);
static_assert(kMaxPositions <= 1024, "zenz (GPT-2) has 1024 positions");

// An upper bound of the tokens of `reading` (hiragana or katakana, as the
// composer gives it; zenz takes it in katakana): 1 for a character that is
// one token in the zenz vocabulary (kana but ヷヸヹヺ, ー, 、。, the
// ideographic space, ASCII, full-width ASCII but ＇), else its UTF-8 bytes.
int ReadingWeight(absl::string_view reading);
// Whether ReadingWeight counts the character `c` as one token.
bool IsOneTokenChar(char32_t c);

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_ZENZ_LIMITS_H_
