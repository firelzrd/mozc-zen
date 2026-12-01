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

#include "zenz/zenz_limits.h"

#include <cstddef>

#include "absl/strings/string_view.h"

namespace mozc::zenz {

bool IsOneTokenChar(char32_t c) {
  return (c >= 0x20 && c <= 0x7E) ||       // ASCII
         c == 0x3000 ||                     // ideographic space
         c == 0x3001 || c == 0x3002 ||      // 、。
         (c >= 0x3041 && c <= 0x3096) ||    // hiragana (katakana for zenz)
         (c >= 0x30A1 && c <= 0x30F6) ||    // katakana but ヷヸヹヺ
         c == 0x30FC ||                     // ー
         (c >= 0xFF01 && c <= 0xFF5E && c != 0xFF07);  // full-width ASCII
}

int ReadingWeight(absl::string_view reading) {
  int weight = 0;
  for (size_t i = 0; i < reading.size();) {
    // One UTF-8 character: its bytes and code point (an invalid byte
    // counts as a character of one byte).
    const unsigned char b = reading[i];
    const size_t n = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
    char32_t c = n == 1 ? b : b & (0x7F >> n);
    size_t k = 1;
    for (; k < n && i + k < reading.size(); ++k) {
      c = (c << 6) | (static_cast<unsigned char>(reading[i + k]) & 0x3F);
    }
    weight += k == n && IsOneTokenChar(c) ? 1 : static_cast<int>(k);
    i += k;
  }
  return weight;
}

}  // namespace mozc::zenz
