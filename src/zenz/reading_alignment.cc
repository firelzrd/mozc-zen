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

#include "zenz/reading_alignment.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/strings/unicode.h"
#include "base/util.h"

namespace mozc::zenz {
namespace {

// How a conversion is aligned to its reading. Each character of the value
// either stands for the reading character it equals (katakana for hiragana,
// full-width for half-width) or, unless it is kana, punctuation or a bracket,
// consumes reading:
// - A kanji (or any other character not covered below) consumes 1 to
//   kMaxReadingPerChar reading characters.
// - A Latin run, a maximal run of Latin letters and digits (ASCII, full-width
//   or Latin-1 / Latin Extended-A/B) together with the joiners that follow
//   one inside a name (space, . - + # & ', as in "Raspberry Pi", "Node.js",
//   "Wi-Fi", "C++", "C#", "AT&T"), stands for its reading as one unit: how
//   its letters divide the reading is unknown (C-l-a-u-d-e for く-ら-う-ど),
//   only the run's length bounds it. A run of n characters consumes
//   ceil(n / kLatinCharsPerReading) to n * kMaxReadingPerChar reading
//   characters: at most as many as kanji ("WWW" is 15 kana), at least one
//   per three characters, as English and French spelling seldom takes more
//   letters for a kana ("through" スルー, "Rousseau" ルソー); the lower bound
//   also keeps a model that repeats a letter or joiner from running on
//   without consuming reading, as the fit check in decoding relies on.
//   Letters and digits are one run ("Python3", "Windows 11"; "1000" for
//   せん needs it too). A run starts with a letter or digit; a joiner
//   anywhere else is punctuation, which only stands for itself.
// Per character, this is: the run's characters 0, 3, 6, ... consume 1 to
// kMaxReadingPerChar reading characters, the others 0 to kMaxReadingPerChar.
// The run index is a property of the value alone, so a decoder's state stays
// the set of reading positions the output can end at (ReadingPrefix), and a
// run not finished yet simply ends anywhere its length allows so far.
constexpr size_t kMaxReadingPerChar = 6;
// What a character usually stands for at most (一 いち, 辛 から, 承
// うけたまわ is rare), for telling whether an output covers the reading
// (ReadingPrefix::Choose).
constexpr size_t kNaturalReadingPerChar = 3;
constexpr size_t kLatinCharsPerReading = 3;

std::vector<char32_t> ToCodepoints(absl::string_view s) {
  std::vector<char32_t> out;
  while (!s.empty()) {
    size_t len = 0;
    out.push_back(Util::Utf8ToCodepoint(s, &len));
    s.remove_prefix(len > 0 ? len : 1);
  }
  return out;
}

// Half-width katakana (U+FF66 ｦ .. U+FF9D ﾝ, with ｰ) and the two marks that
// follow them (U+FF9E ﾞ, U+FF9F ﾟ): ｺﾝﾋﾟｭｰﾀ is こんぴゅーた in seven
// characters, the two marks standing for no reading of their own.
bool IsHalfWidthKana(char32_t c) { return c >= 0xFF66 && c <= 0xFF9D; }
bool IsHalfWidthMark(char32_t c) { return c == 0xFF9E || c == 0xFF9F; }

// The hiragana of a half-width katakana, without the mark (ﾋ for ひ, び, ぴ).
char32_t HalfWidthKanaBase(char32_t c) {
  static constexpr char32_t kBase[] =
      U"をぁぃぅぇぉゃゅょっーあいうえおかきくけこさしすせそたちつてと"
      U"なにぬねのはひふへほまみむめもやゆよらりるれろわん";
  static_assert(sizeof(kBase) / sizeof(kBase[0]) == 0xFF9D - 0xFF66 + 2);
  return kBase[c - 0xFF66];
}

// A voiced or half-voiced hiragana as its plain one (が as か, ぱ as は).
char32_t Unvoiced(char32_t c) {
  if (c >= 0x304C && c <= 0x3062 && c % 2 == 0) return c - 1;  // が .. ぢ
  switch (c) {
    case 0x3065: case 0x3067: case 0x3069: return c - 1;  // づ で ど
    case 0x3070: case 0x3071: return 0x306F;              // ば ぱ
    case 0x3073: case 0x3074: return 0x3072;              // び ぴ
    case 0x3076: case 0x3077: return 0x3075;              // ぶ ぷ
    case 0x3079: case 0x307A: return 0x3078;              // べ ぺ
    case 0x307C: case 0x307D: return 0x307B;              // ぼ ぽ
    case 0x3094: return 0x3046;                           // ゔ
    default: return c;
  }
}

// Whether `mark` (ﾞ or ﾟ) is the voicing of `reading_char`: が and not か
// take ﾞ, ぱ and not は take ﾟ.
bool VoicedBy(char32_t mark, char32_t reading_char) {
  const char32_t h = reading_char >= 0x30A1 && reading_char <= 0x30F6
                         ? reading_char - 0x60
                         : reading_char;
  const bool half_voiced = h == 0x3071 || h == 0x3074 || h == 0x3077 ||
                           h == 0x307A || h == 0x307D;
  return mark == 0xFF9F ? half_voiced : (Unvoiced(h) != h && !half_voiced);
}

bool IsKana(char32_t c) {
  return (c >= 0x3041 && c <= 0x309F) || (c >= 0x30A1 && c <= 0x30FA) ||
         c == 0x30FC ||  // ー
         IsHalfWidthKana(c) || IsHalfWidthMark(c);
}

char32_t ToHiragana(char32_t c) {
  return (c >= 0x30A1 && c <= 0x30F6) ? c - 0x60 : c;
}

// Folds full-width ASCII and the ideographic space to ASCII.
char32_t FoldWidth(char32_t c) {
  if (c >= 0xFF01 && c <= 0xFF5E) return c - 0xFEE0;
  if (c == 0x3000) return 0x20;
  return c;
}

// Punctuation and brackets only stand for themselves; they never consume
// reading like kanji, digits or Latin letters do (except the joiners inside
// a Latin run, see above).
bool IsSymbol(char32_t c) {
  c = FoldWidth(c);
  if (c < 0x80) {
    return (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) ||
           (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E) || c == 0x20;
  }
  // CJK punctuation and ・, but not 々 〆 〇 〻, which are written for
  // reading like kanji (人々, 〆切, 〇〇).
  if (c >= 0x3005 && c <= 0x3007) return false;
  if (c == 0x303B) return false;
  return (c >= 0x3000 && c <= 0x303F) || c == 0x30FB;
}

bool IsLatinAlnum(char32_t c) {
  c = FoldWidth(c);
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
         (c >= 'a' && c <= 'z') ||
         // Latin-1 Supplement letters (not × ÷), Latin Extended-A and -B.
         (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7);
}

// Joiners continue a Latin run (and are punctuation elsewhere).
bool IsLatinJoiner(char32_t c) {
  c = FoldWidth(c);
  return c == ' ' || c == '.' || c == '-' || c == '+' || c == '#' ||
         c == '&' || c == '\'';
}

// The fewest reading characters `c` consumes when it does not stand for a
// reading character itself, or -1 if it can only stand for one. `run` is
// the number of Latin run characters just before `c`, updated to include it.
int MinConsumed(char32_t c, size_t& run) {
  if (IsLatinAlnum(c) || (run > 0 && IsLatinJoiner(c))) {
    return run++ % kLatinCharsPerReading == 0 ? 1 : 0;
  }
  run = 0;
  return (IsKana(c) || IsSymbol(c)) ? -1 : 1;
}

// The value character stands for the reading character itself.
bool Matches(char32_t value_char, char32_t reading_char) {
  // A half-width katakana stands for the plain, voiced or half-voiced kana
  // (its mark follows it and consumes no reading: see Step).
  if (IsHalfWidthKana(value_char)) {
    return HalfWidthKanaBase(value_char) ==
           Unvoiced(ToHiragana(reading_char));
  }
  return FoldWidth(ToHiragana(value_char)) ==
         FoldWidth(ToHiragana(reading_char));
}

std::string ToUtf8(absl::Span<const char32_t> cps) {
  std::string out;
  for (char32_t c : cps) Util::CodepointToUtf8Append(c, &out);
  return out;
}

// Sentence punctuation the model may add at the end (the caller strips it).
bool IsSentencePunctuation(char32_t c) {
  c = FoldWidth(c);
  return c == 0x3002 || c == 0x3001 || c == '!' || c == '?' || c == '.' ||
         c == ',';  // 。、
}

}  // namespace

ReadingPrefix::ReadingPrefix(absl::string_view reading)
    : reading_(ToCodepoints(reading)) {
  state_.reach.assign(reading_.size() + 1, false);
  state_.trail.assign(reading_.size() + 1, false);
  state_.reach[0] = true;
  natural_ = state_;
}

bool ReadingPrefix::State::Empty() const {
  for (size_t i = 0; i < reach.size(); ++i) {
    if (reach[i] || trail[i]) return false;
  }
  return true;
}

ReadingPrefix::State ReadingPrefix::Step(const State& from,
                                         absl::string_view text,
                                         const bool natural) const {
  const size_t max_per_char =
      natural ? kNaturalReadingPerChar : kMaxReadingPerChar;
  const size_t R = reading_.size();
  State state = from;
  for (const char32_t c : ToCodepoints(text)) {
    if (IsHalfWidthMark(c)) {
      // The mark of the half-width kana before it (once), no reading of its
      // own: nowhere else, and only for a reading that is voiced so.
      std::vector<bool> reach(R + 1, false);
      if (state.half_kana) {
        for (size_t i = 1; i <= R; ++i) {
          reach[i] = state.reach[i] && VoicedBy(c, reading_[i - 1]);
        }
      }
      state.reach = std::move(reach);
      state.trail.assign(R + 1, false);
      state.half_kana = false;
      continue;
    }
    State next{std::vector<bool>(R + 1, false), std::vector<bool>(R + 1, false),
               state.run};
    next.half_kana = IsHalfWidthKana(c);
    const int min_consumed = MinConsumed(c, next.run);
    for (size_t i = 0; i <= R; ++i) {
      if (!state.reach[i]) continue;
      if (i < R && Matches(c, reading_[i])) next.reach[i + 1] = true;
      if (min_consumed >= 0) {
        for (size_t k = min_consumed; k <= max_per_char && i + k <= R;
             ++k) {
          // Naturally, nothing stands for a typed symbol but itself.
          if (natural && k > 0 && IsSymbol(reading_[i + k - 1])) break;
          next.reach[i + k] = true;
        }
      }
    }
    // Only more such punctuation may follow punctuation that was not typed.
    if (IsSentencePunctuation(c)) {
      for (size_t i = 0; i <= R; ++i) {
        next.trail[i] = state.reach[i] || state.trail[i];
      }
    }
    state = std::move(next);
  }
  return state;
}

bool ReadingPrefix::CanAppend(absl::string_view text) const {
  return !Step(state_, text, false).Empty();
}

void ReadingPrefix::Append(absl::string_view text) {
  state_ = Step(state_, text, false);
  natural_ = Step(natural_, text, true);
}

int ReadingPrefix::Choose(
    absl::Span<const std::optional<std::string>> texts) const {
  if (texts.empty()) return -1;
  if (!texts[0].has_value() || CanAppend(*texts[0])) return 0;
  const size_t R = reading_.size();
  if (natural_.reach[R] || natural_.trail[R]) return -1;
  for (size_t i = 1; i < texts.size(); ++i) {
    if (!texts[i].has_value()) return i;  // the end
    const std::vector<char32_t> cps = ToCodepoints(*texts[i]);
    if (cps.empty() || !std::all_of(cps.begin(), cps.end(), [](char32_t c) {
          return IsKana(c) || IsSymbol(c);
        })) {
      continue;
    }
    const State next = Step(natural_, *texts[i], true);
    if (std::find(next.reach.begin(), next.reach.end(), true) !=
        next.reach.end()) {
      return i;
    }
  }
  return -1;
}

std::vector<size_t> ReadingPrefix::Ends() const {
  std::vector<size_t> ends;
  for (size_t i = 0; i < state_.reach.size(); ++i) {
    if (state_.reach[i]) ends.push_back(i);
  }
  return ends;
}

bool ReadingPrefix::Restrict(absl::Span<const size_t> ends) {
  std::vector<bool> reach(state_.reach.size(), false);
  bool any = false;
  for (const size_t e : ends) {
    if (e < reach.size() && state_.reach[e]) any = reach[e] = true;
  }
  if (!any) return false;
  state_.reach = std::move(reach);
  state_.trail.assign(state_.trail.size(), false);
  // Where the output ends is known now, however naturally it got there
  // (承 for うけたまわ).
  natural_ = state_;
  return true;
}

std::string MatchSymbolForms(absl::string_view value,
                             absl::string_view reference) {
  std::vector<std::pair<char32_t, char32_t>> forms;  // folded -> as written
  for (char32_t c : ToCodepoints(reference)) {
    if (IsSymbol(c)) forms.emplace_back(FoldWidth(c), c);
  }
  std::vector<char32_t> v = ToCodepoints(value);
  for (char32_t& c : v) {
    if (!IsSymbol(c)) continue;
    for (const auto& [folded, written] : forms) {
      if (folded == FoldWidth(c)) {
        c = written;
        break;
      }
    }
  }
  return ToUtf8(v);
}

std::optional<std::vector<AlignedSpan>> AlignToSpans(
    absl::string_view reading, absl::string_view value,
    absl::Span<const std::string> span_keys) {
  const std::vector<char32_t> r = ToCodepoints(reading);
  std::vector<char32_t> v = ToCodepoints(value);
  const size_t R = r.size(), V = v.size();
  // The fewest reading characters each value character consumes, or -1.
  std::vector<int> min_consumed(V);
  size_t run = 0;
  for (size_t j = 0; j < V; ++j) min_consumed[j] = MinConsumed(v[j], run);

  // ok[i][j]: value[j..] can be aligned to reading[i..].
  std::vector<std::vector<uint8_t>> ok(R + 1, std::vector<uint8_t>(V + 1, 0));
  ok[R][V] = 1;
  for (size_t i = R + 1; i-- > 0;) {
    for (size_t j = V; j-- > 0;) {
      const char32_t c = v[j];
      bool good = false;
      if (IsHalfWidthMark(c)) {
        // Consumes no reading; only after a half-width kana.
        good = j > 0 && IsHalfWidthKana(v[j - 1]) && i > 0 &&
               VoicedBy(c, r[i - 1]) && ok[i][j + 1];
      } else if (i < R && Matches(c, r[i]) && ok[i + 1][j + 1]) {
        good = true;
      } else if (min_consumed[j] >= 0) {
        // k == 0 reads ok[i][j + 1], already set (j goes down).
        for (size_t k = min_consumed[j]; k <= kMaxReadingPerChar && i + k <= R;
             ++k) {
          if (ok[i + k][j + 1]) {
            good = true;
            break;
          }
        }
      }
      ok[i][j] = good;
    }
  }
  if (!ok[0][0]) return std::nullopt;

  // Walk one alignment (prefer the 1:1 match, then the shortest reading) and
  // record the value position at each reading position on the path.
  std::vector<std::optional<size_t>> at(R + 1);
  size_t i = 0, j = 0, last_i = 0;
  at[0] = 0;
  // Positions inside a run of consuming characters (e.g. 会議 for かいぎ, or
  // a Latin run) are ambiguous and are not recorded.
  bool prev_consuming = false;
  while (j < V) {
    const char32_t c = v[j];
    bool consuming = false;
    if (IsHalfWidthMark(c)) {
      // The mark of the kana before it: no reading of its own.
    } else if (i < R && Matches(c, r[i]) && ok[i + 1][j + 1]) {
      // Keep the typed width of symbols, digits and Latin letters (zenz
      // outputs half-width, the composer may give full-width).
      if (!IsKana(c)) v[j] = r[i];
      ++i;
    } else {
      size_t k = min_consumed[j];
      while (!ok[i + k][j + 1]) ++k;
      i += k;
      consuming = true;
    }
    if (consuming && prev_consuming) {
      // The boundary before this character was inside the run.
      at[last_i] = std::nullopt;
    }
    ++j;
    at[i] = j;
    last_i = i;
    prev_consuming = consuming;
  }
  if (i != R) return std::nullopt;

  std::vector<AlignedSpan> out;
  size_t pos = 0, start_r = 0;
  for (const std::string& key : span_keys) {
    pos += Util::CharsLen(key);
    if (pos > R) return std::nullopt;
    if (!at[pos].has_value() && pos != R) continue;  // merge with the next
    const size_t vb = *at[start_r], ve = (pos == R) ? V : *at[pos];
    out.push_back(
        {ToUtf8(absl::MakeConstSpan(r).subspan(start_r, pos - start_r)),
         ToUtf8(absl::MakeConstSpan(v).subspan(vb, ve - vb))});
    start_r = pos;
  }
  if (pos != R) return std::nullopt;
  return out;
}

}  // namespace mozc::zenz

namespace mozc::zenz {
namespace {

bool IsKanjiChar(char32_t c) {
  return (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF) ||
         (c >= 0xF900 && c <= 0xFAFF) || c == 0x3005 ||
         (c >= 0x20000 && c <= 0x2FA1F);
}

// A run of at least two copies of the same two or more kanji (高校高校): what
// the model writes when it does not stop, whatever the reading's length.
bool IsRepetition(const std::vector<char32_t>& chars) {
  const size_t n = chars.size();
  for (size_t unit = 2; unit * 2 <= n; ++unit) {
    if (n % unit != 0) continue;
    bool same = true;
    for (size_t i = unit; i < n && same; ++i) same = chars[i] == chars[i - unit];
    if (same) return true;
  }
  return false;
}

}  // namespace

bool ReadsAsKeys(absl::Span<const AlignedSpan> pieces,
                 const ReadsAs& reads_as) {
  if (!reads_as) return true;
  for (const AlignedSpan& piece : pieces) {
    const std::vector<char32_t> chars = ToCodepoints(piece.value);
    if (chars.size() < 2 || !std::all_of(chars.begin(), chars.end(),
                                         IsKanjiChar)) {
      continue;
    }
    if (Util::CharsLen(piece.key) * 4 > chars.size() * 5 &&
        !IsRepetition(chars)) {
      continue;
    }
    if (!reads_as(piece.value, piece.key)) return false;
  }
  return true;
}

bool SurfaceReadsAsReading(absl::string_view reading,
                           absl::string_view surface,
                           const ReadsAs& reads_as) {
  if (!reads_as) return true;
  const std::vector<std::string> span_keys = {std::string(reading)};
  const std::optional<std::vector<AlignedSpan>> spans =
      AlignToSpans(reading, surface, span_keys);
  return !spans.has_value() || ReadsAsKeys(*spans, reads_as);
}

}  // namespace mozc::zenz
