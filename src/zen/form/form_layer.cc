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

#include "zen/form/form_layer.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/types/span.h"

namespace mozc::zen::form {
namespace {

// The full-width katakana (and punctuation) of the half-width characters
// U+FF61..U+FF9D, in order. The marks U+FF9E and U+FF9F are separate.
constexpr char32_t kFullOfHalf[] =
    U"。「」、・ヲァィゥェォャュョッーアイウエオカキクケコサシスセソタチツテトナニヌネノハ"
    U"ヒフヘホマミムメモヤユヨラリルレロワン";
constexpr size_t kHalfCount = sizeof(kFullOfHalf) / sizeof(char32_t) - 1;
static_assert(kHalfCount == 0xFF9D - 0xFF61 + 1, "one entry per half-width");

constexpr char32_t kHalfFirst = 0xFF61;
constexpr char32_t kHalfVoiced = 0xFF9E;
constexpr char32_t kHalfSemiVoiced = 0xFF9F;
constexpr char32_t kFullVoiced = 0x309B;
constexpr char32_t kFullSemiVoiced = 0x309C;

std::vector<char32_t> Decode(std::string_view s) {
  std::vector<char32_t> out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    char32_t cp = c;
    if (c >= 0xF0) {
      len = 4;
      cp = c & 0x07;
    } else if (c >= 0xE0) {
      len = 3;
      cp = c & 0x0F;
    } else if (c >= 0xC0) {
      len = 2;
      cp = c & 0x1F;
    }
    for (size_t k = 1; k < len && i + k < s.size(); ++k) {
      cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
    }
    out.push_back(cp);
    i += len;
  }
  return out;
}

void Append(char32_t cp, std::string* out) {
  if (cp < 0x80) {
    out->push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

// The katakana that have a voiced form (カ..ト, ハ..ホ by +1; ウ, ワ, ヲ to
// ヴ ヷ ヺ) and those that also have a semi-voiced one (ハ..ホ by +2).
constexpr char32_t kVoiceable[] =
    U"カキクケコサシスセソタチツテトハヒフヘホウワヲ";
constexpr char32_t kSemiVoiceable[] = U"ハヒフヘホ";

bool Contains(const char32_t* set, char32_t c) {
  for (; *set != 0; ++set) {
    if (*set == c) return true;
  }
  return false;
}

bool IsVoiceable(char32_t c) { return Contains(kVoiceable, c); }
bool IsSemiVoiceable(char32_t c) { return Contains(kSemiVoiceable, c); }

char32_t Voiced(char32_t c) {
  if (c == 0x30A6) return 0x30F4;  // ウ -> ヴ
  if (c == 0x30EF) return 0x30F7;  // ワ -> ヷ
  if (c == 0x30F2) return 0x30FA;  // ヲ -> ヺ
  return c + 1;
}

char32_t SemiVoiced(char32_t c) { return c + 2; }

// The base and the half-width mark of a full-width voiced / semi-voiced
// katakana, if it is one.
bool Unvoice(char32_t c, char32_t* base, char32_t* mark) {
  for (const char32_t* p = kVoiceable; *p != 0; ++p) {
    if (Voiced(*p) == c) {
      *base = *p;
      *mark = kHalfVoiced;
      return true;
    }
  }
  for (const char32_t* p = kSemiVoiceable; *p != 0; ++p) {
    if (SemiVoiced(*p) == c) {
      *base = *p;
      *mark = kHalfSemiVoiced;
      return true;
    }
  }
  return false;
}

// The half-width form of a full-width canonical character (1 or 2 chars).
bool HalfOf(char32_t canonical, char32_t* first, char32_t* second) {
  *second = 0;
  if (canonical == kFullVoiced) { *first = kHalfVoiced; return true; }
  if (canonical == kFullSemiVoiced) { *first = kHalfSemiVoiced; return true; }
  char32_t base = canonical, mark = 0;
  if (Unvoice(canonical, &base, &mark)) *second = mark;
  for (size_t i = 0; i < kHalfCount; ++i) {
    if (kFullOfHalf[i] == base) {
      *first = kHalfFirst + static_cast<char32_t>(i);
      return true;
    }
  }
  *second = 0;
  return false;
}

bool IsFullWidthAsciiVariant(char32_t c) {
  return (c >= 0xFF01 && c <= 0xFF5E) || c == 0x3000;
}

}  // namespace

Width CanonicalWidth(FormGroup group) {
  switch (group) {
    case FormGroup::kKatakana:
    case FormGroup::kJapanesePunct:
    case FormGroup::kJapaneseMarks:
      return Width::kFull;
    default:
      return Width::kHalf;
  }
}

FormGroup GroupOf(char32_t c) {
  if (c < 0x80) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
      return FormGroup::kAlphabet;
    }
    if (c >= '0' && c <= '9') return FormGroup::kDigit;
    switch (c) {
      case ' ': return FormGroup::kSpace;
      case '(': case ')': case '{': case '}': case '[': case ']':
        return FormGroup::kBrackets;
      case '.': case ',': return FormGroup::kDotComma;
      case '"': case '\'': return FormGroup::kQuotes;
      case ':': case ';': return FormGroup::kColonSemicolon;
      case '#': case '%': case '&': case '@': case '$': case '^': case '_':
      case '|': case '`': case '\\':
        return FormGroup::kSymbols;
      case '~': return FormGroup::kTilde;
      case '<': case '>': case '=': case '+': case '-': case '/': case '*':
        return FormGroup::kMath;
      case '?': case '!': return FormGroup::kQuestionExclaim;
      default: return FormGroup::kNone;
    }
  }
  if (c == 0x3002 || c == 0x3001) return FormGroup::kJapanesePunct;
  if (c == 0x30FB || c == 0x300C || c == 0x300D) {
    return FormGroup::kJapaneseMarks;
  }
  if ((c >= 0x30A1 && c <= 0x30FA) || c == 0x30FC || c == kFullVoiced ||
      c == kFullSemiVoiced) {
    return FormGroup::kKatakana;
  }
  return FormGroup::kNone;
}

namespace {

// Whether a canonical character has a variant form to be in.
bool HasVariant(char32_t c) {
  if (c >= 0x20 && c <= 0x7E) return true;
  char32_t first = 0, second = 0;
  return HalfOf(c, &first, &second);
}

// The canonical form of a variant character, if it is one (not the pair of a
// voiced mark: Canonicalize handles those).
std::optional<char32_t> FoldOne(char32_t c) {
  if (c >= 0xFF01 && c <= 0xFF5E) return c - 0xFEE0;
  if (c == 0x3000) return char32_t{0x20};
  if (c >= kHalfFirst && c < kHalfFirst + kHalfCount) {
    return kFullOfHalf[c - kHalfFirst];
  }
  if (c == kHalfVoiced) return kFullVoiced;
  if (c == kHalfSemiVoiced) return kFullSemiVoiced;
  return std::nullopt;
}

}  // namespace

std::optional<CanonicalText> CanonicalText::FromStored(std::string text) {
  for (char32_t c : Decode(text)) {
    if (FoldOne(c).has_value()) return std::nullopt;
  }
  return CanonicalText(std::move(text));
}

size_t CanonicalText::size() const {
  size_t n = 0;
  for (unsigned char c : text_) {
    if ((c & 0xC0) != 0x80) ++n;
  }
  return n;
}

FormRecord FormRecord::FromRuns(std::vector<Run> runs) {
  runs.erase(std::remove_if(runs.begin(), runs.end(),
                            [](const Run& r) { return r.begin >= r.end; }),
             runs.end());
  std::sort(runs.begin(), runs.end(),
            [](const Run& a, const Run& b) { return a.begin < b.begin; });
  FormRecord record;
  for (const Run& run : runs) {
    if (!record.runs_.empty() && run.begin <= record.runs_.back().end) {
      record.runs_.back().end = std::max(record.runs_.back().end, run.end);
    } else {
      record.runs_.push_back(run);
    }
  }
  return record;
}

bool FormRecord::IsVariantAt(size_t pos) const {
  for (const Run& run : runs_) {
    if (pos < run.begin) return false;
    if (pos < run.end) return true;
  }
  return false;
}

FormRecord FormRecord::Splice(size_t begin, size_t end, size_t new_len) const {
  const ptrdiff_t delta = static_cast<ptrdiff_t>(new_len) -
                          static_cast<ptrdiff_t>(end - begin);
  auto shifted = [delta](size_t v) {
    return static_cast<size_t>(static_cast<ptrdiff_t>(v) + delta);
  };
  std::vector<Run> out;
  for (const Run& run : runs_) {
    if (run.end <= begin) {
      out.push_back(run);
    } else if (run.begin >= end && !(run.begin == begin && begin == end)) {
      out.push_back({shifted(run.begin), shifted(run.end)});
    } else if (run.begin <= begin && end <= run.end) {
      out.push_back({run.begin, shifted(run.end)});  // inside: keeps its form
    } else {
      if (run.begin < begin) out.push_back({run.begin, begin});
      if (run.end > end) out.push_back({shifted(end), shifted(run.end)});
    }
  }
  return FromRuns(std::move(out));
}

FormRecord FormRecord::Slice(size_t begin, size_t end) const {
  std::vector<Run> out;
  for (const Run& run : runs_) {
    const size_t b = std::max(run.begin, begin);
    const size_t e = std::min(run.end, end);
    if (b < e) out.push_back({b - begin, e - begin});
  }
  return FromRuns(std::move(out));
}

PositionMap::Canon PositionMap::ToCanonical(size_t ime_pos) const {
  if (ime_pos >= ime_size_ || ime_starts_.empty()) {
    return {ime_starts_.size(), false};
  }
  const auto it =
      std::upper_bound(ime_starts_.begin(), ime_starts_.end(), ime_pos);
  const size_t index = static_cast<size_t>(it - ime_starts_.begin()) - 1;
  return {index, ime_starts_[index] != ime_pos};
}

size_t PositionMap::ToIme(size_t canon_pos) const {
  if (canon_pos >= ime_starts_.size()) return ime_size_;
  return ime_starts_[canon_pos];
}

Folded Canonicalize(std::string_view ime) {
  const std::vector<char32_t> in = Decode(ime);
  std::string canonical;
  std::vector<FormRecord::Run> runs;
  std::vector<size_t> starts;
  size_t count = 0;
  auto emit = [&](char32_t c, bool variant, size_t ime_start) {
    Append(c, &canonical);
    starts.push_back(ime_start);
    if (variant) {
      if (!runs.empty() && runs.back().end == count) {
        ++runs.back().end;
      } else {
        runs.push_back({count, count + 1});
      }
    }
    ++count;
  };
  for (size_t i = 0; i < in.size();) {
    const char32_t c = in[i];
    const std::optional<char32_t> folded = FoldOne(c);
    if (!folded.has_value()) {
      emit(c, false, i);
      ++i;
      continue;
    }
    if (c >= kHalfFirst && c < kHalfFirst + kHalfCount && i + 1 < in.size()) {
      const char32_t next = in[i + 1];
      if (next == kHalfVoiced && IsVoiceable(*folded)) {
        emit(Voiced(*folded), true, i);
        i += 2;
        continue;
      }
      if (next == kHalfSemiVoiced && IsSemiVoiceable(*folded)) {
        emit(SemiVoiced(*folded), true, i);
        i += 2;
        continue;
      }
    }
    emit(*folded, true, i);
    ++i;
  }
  Folded result;
  result.text = CanonicalText(std::move(canonical));
  result.forms = FormRecord::FromRuns(std::move(runs));
  result.positions = PositionMap(std::move(starts), in.size());
  return result;
}

std::string Render(const CanonicalText& text, const FormRecord& forms) {
  const std::vector<char32_t> in = Decode(text.str());
  std::string out;
  for (size_t i = 0; i < in.size(); ++i) {
    const char32_t c = in[i];
    if (!forms.IsVariantAt(i)) {
      Append(c, &out);
    } else if (c >= 0x21 && c <= 0x7E) {
      Append(c + 0xFEE0, &out);
    } else if (c == 0x20) {
      Append(0x3000, &out);
    } else {
      char32_t first = 0, second = 0;
      if (HalfOf(c, &first, &second)) {
        Append(first, &out);
        if (second != 0) Append(second, &out);
      } else {
        Append(c, &out);
      }
    }
  }
  return out;
}

FormRecord VariantFormsOf(const CanonicalText& text,
                          absl::Span<const FormGroup> groups) {
  const std::vector<char32_t> chars = Decode(text.str());
  std::vector<FormRecord::Run> runs;
  for (size_t i = 0; i < chars.size(); ++i) {
    if (!HasVariant(chars[i])) continue;
    const FormGroup group = GroupOf(chars[i]);
    if (std::find(groups.begin(), groups.end(), group) == groups.end()) {
      continue;
    }
    if (!runs.empty() && runs.back().end == i) {
      ++runs.back().end;
    } else {
      runs.push_back({i, i + 1});
    }
  }
  return FormRecord::FromRuns(std::move(runs));
}

LastForms::LastForms() {
  forms_.fill(Width::kFull);
  forms_[static_cast<size_t>(FormGroup::kAlphabet)] = Width::kHalf;
  forms_[static_cast<size_t>(FormGroup::kDigit)] = Width::kHalf;
}

FormRecord ResolveForms(const CanonicalText& text, Stage stage,
                        const FormRules& rules, const LastForms& last,
                        absl::Span<const ExplicitForm> explicit_forms) {
  const std::vector<char32_t> chars = Decode(text.str());
  std::vector<bool> variant(chars.size(), false);
  for (size_t i = 0; i < chars.size(); ++i) {
    const FormGroup group = GroupOf(chars[i]);
    if (group == FormGroup::kNone || !HasVariant(chars[i])) continue;
    const GroupRule rule = rules.Get(group);
    const FormRule r = stage == Stage::kPreedit ? rule.preedit : rule.conversion;
    Width width = last.Get(group);
    if (r == FormRule::kFull) width = Width::kFull;
    if (r == FormRule::kHalf) width = Width::kHalf;
    variant[i] = width != CanonicalWidth(group);
  }
  for (const ExplicitForm& e : explicit_forms) {
    for (size_t i = e.begin; i < e.end && i < chars.size(); ++i) {
      const FormGroup group = GroupOf(chars[i]);
      if (group == FormGroup::kNone || !HasVariant(chars[i])) continue;
      variant[i] = e.forms.IsVariantAt(i);
    }
  }
  std::vector<FormRecord::Run> runs;
  for (size_t i = 0; i < variant.size(); ++i) {
    if (!variant[i]) continue;
    if (!runs.empty() && runs.back().end == i) {
      ++runs.back().end;
    } else {
      runs.push_back({i, i + 1});
    }
  }
  return FormRecord::FromRuns(std::move(runs));
}

std::optional<FormAlternatives> Alternatives(const CanonicalText& text,
                                             const FormRules& rules,
                                             const LastForms& last) {
  const std::vector<char32_t> chars = Decode(text.str());
  std::vector<bool> flippable(chars.size(), false);
  bool any = false;
  for (size_t i = 0; i < chars.size(); ++i) {
    if (HasVariant(chars[i]) && GroupOf(chars[i]) != FormGroup::kNone) {
      flippable[i] = true;
      any = true;
    }
  }
  if (!any) return std::nullopt;
  const FormRecord primary_forms =
      ResolveForms(text, Stage::kConversion, rules, last, {});
  std::vector<FormRecord::Run> runs;
  for (size_t i = 0; i < chars.size(); ++i) {
    if (!flippable[i] || primary_forms.IsVariantAt(i)) continue;
    // The primary has the canonical form here: the alternative is the variant.
    if (!runs.empty() && runs.back().end == i) {
      ++runs.back().end;
    } else {
      runs.push_back({i, i + 1});
    }
  }
  // Where the primary has the variant, the alternative is the canonical form.
  FormAlternatives out;
  out.primary = Render(text, primary_forms);
  out.secondary = Render(text, FormRecord::FromRuns(std::move(runs)));
  return out;
}

}  // namespace mozc::zen::form
