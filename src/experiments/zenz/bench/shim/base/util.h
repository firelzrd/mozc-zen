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

// Minimal stand-in for zenz_model_bench (compiles zenz/zenz_model.cc
// without Bazel); not the real library.
#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
namespace mozc {
class Util {
 public:
  enum ScriptType { UNKNOWN_SCRIPT, KATAKANA, HIRAGANA, KANJI, NUMBER, ALPHABET };
  static char32_t Utf8ToCodepoint(std::string_view s, size_t* n) {
    if (s.empty()) { *n = 0; return 0; }
    const unsigned char c = s[0];
    size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (len == 0 || len > s.size()) { *n = 1; return 0xFFFD; }
    char32_t cp = len == 1 ? c : c & (0x7F >> len);
    for (size_t i = 1; i < len; ++i) {
      const unsigned char d = s[i];
      if ((d & 0xC0) != 0x80) { *n = 1; return 0xFFFD; }
      cp = (cp << 6) | (d & 0x3F);
    }
    *n = len;
    return cp;
  }
  static void CodepointToUtf8Append(char32_t c, std::string* out) {
    if (c < 0x80) {
      *out += static_cast<char>(c);
    } else if (c < 0x800) {
      *out += static_cast<char>(0xC0 | (c >> 6));
      *out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      *out += static_cast<char>(0xE0 | (c >> 12));
      *out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      *out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
      *out += static_cast<char>(0xF0 | (c >> 18));
      *out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
      *out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      *out += static_cast<char>(0x80 | (c & 0x3F));
    }
  }
  static bool IsValidUtf8(std::string_view s) {
    while (!s.empty()) {
      size_t n = 0;
      const char32_t c = Utf8ToCodepoint(s, &n);
      if (c == 0xFFFD && n == 1 && (unsigned char)s[0] >= 0x80) return false;
      s.remove_prefix(n);
    }
    return true;
  }
  static size_t CharsLen(std::string_view s) {
    size_t k = 0;
    for (size_t n = 0; !s.empty(); ++k) { Utf8ToCodepoint(s, &n); s.remove_prefix(n ? n : 1); }
    return k;
  }
  static std::string_view Utf8SubString(std::string_view s, size_t start, size_t len = std::string_view::npos) {
    size_t n = 0, i = 0;
    while (i < start && !s.empty()) { Utf8ToCodepoint(s, &n); s.remove_prefix(n ? n : 1); ++i; }
    std::string_view rest = s;
    size_t bytes = 0;
    for (i = 0; i < len && !rest.empty(); ++i) { Utf8ToCodepoint(rest, &n); n = n ? n : 1; rest.remove_prefix(n); bytes += n; }
    return s.substr(0, bytes);
  }
  static std::vector<std::string> SplitStringToUtf8Chars(std::string_view s) {
    std::vector<std::string> out;
    while (!s.empty()) {
      size_t n = 0;
      Utf8ToCodepoint(s, &n);
      n = n ? n : 1;
      out.emplace_back(s.substr(0, n));
      s.remove_prefix(n);
    }
    return out;
  }
  // Only what PredictReading needs (not benchmarked): all katakana or not.
  static ScriptType GetScriptType(std::string_view s) {
    if (s.empty()) return UNKNOWN_SCRIPT;
    while (!s.empty()) {
      size_t n = 0;
      const char32_t c = Utf8ToCodepoint(s, &n);
      if (!((c >= 0x30A1 && c <= 0x30FA) || c == 0x30FC)) return UNKNOWN_SCRIPT;
      s.remove_prefix(n ? n : 1);
    }
    return KATAKANA;
  }
};
}  // namespace mozc
