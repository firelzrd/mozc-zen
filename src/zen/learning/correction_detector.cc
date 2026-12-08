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

#include "zen/learning/correction_detector.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/util.h"
#include "dictionary/dictionary_interface.h"
#include "engine/commit_record.h"
#include "zen/form/form_layer.h"
#include "zen/learning/classifier.h"
#include "zen/learning/learned_store.h"
#include "zenz/learned_bias.h"
#include "zenz/learning_policy.h"
#include "zenz/reading_alignment.h"

namespace mozc::zen {
namespace {

// How much of the reading after a correction is kept as its right context.
constexpr size_t kMaxRightChars = 12;

// The punctuation that ends a shown span without being a part of a word.
constexpr absl::string_view kEndPunctuation = "？！。、，．…」?!,.";

using ::mozc::engine::CommitRecord;

// A part of what was shown, over the characters [begin, end) of its
// reading.
struct Piece {
  size_t begin = 0;
  size_t end = 0;
  std::string reading;
  std::string surface;
  bool by_model = false;
  // Some of it was left as its reading by the confidence gate (not written
  // by the model, but not another's either): the model did not say what it
  // would have written there.
  bool gated = false;
  // What wrote each character of `surface` (null: the model), as
  // CommitRecord::Shown::applied; empty: none of it.
  std::vector<zenz::AppliedRef> applied;
};

// A committed span, as DetectCorrections goes through them (merged where
// what was shown does not fit the record's spans: Reconcile).
struct Span {
  size_t begin = 0;
  size_t end = 0;
  std::string reading;
  std::string surface;
  bool chosen = false;
  // The widths of `surface` (CommitRecord::Committed::forms).
  zen::form::FormRecord forms;
};

// Whether the characters [begin, begin + length) of the surface of `shown`
// (of `surface_chars` characters) are all the model's (not speech
// recognition's, not a user dictionary word's, ...). Characters of a span
// the confidence gate left as its reading (`reading` and `surface` of the
// span are the same kana) count as the model's too, and `*gated` is set:
// the user who corrects such a span corrects the model's own hesitation.
bool ByModel(const CommitRecord::Shown& shown, size_t surface_chars,
             size_t begin, size_t length, bool left_as_reading,
             bool* gated) {
  if (shown.writer.size() != surface_chars) return false;
  for (size_t i = begin; i < begin + length; ++i) {
    if (shown.writer[i] == live::Writer::kModel) continue;
    if (shown.writer[i] == live::Writer::kOther && left_as_reading) {
      *gated = true;
      continue;
    }
    return false;
  }
  return true;
}

std::string Join(const std::vector<std::string>& chars) {
  std::string out;
  for (const std::string& c : chars) out += c;
  return out;
}

// The surface of a shown span split at the cuts where the alignment of the
// surface to the reading cannot (it merges the spans at a boundary inside a
// run of kanji: 今何時 of いま|なんじ): `keys`, the reading cut, each of them
// is a surface of the same reading in `dictionary` (or the kana of it). Only
// where there is exactly one such split.
std::optional<std::vector<std::string>> SplitByDictionary(
    const std::vector<std::string>& keys, const std::string& surface,
    const dictionary::DictionaryInterface& dictionary) {
  const std::vector<std::string> chars = Util::SplitStringToUtf8Chars(surface);
  auto word = [&](size_t k, size_t from, size_t to) {
    std::string piece;
    for (size_t i = from; i < to; ++i) piece += chars[i];
    if (piece == keys[k]) return true;
    // The punctuation both end with is not a part of the word (何時？).
    std::string key = keys[k];
    for (;;) {
      std::vector<std::string> kc = Util::SplitStringToUtf8Chars(key);
      std::vector<std::string> pc = Util::SplitStringToUtf8Chars(piece);
      if (kc.size() < 2 || pc.size() < 2 || kc.back() != pc.back() ||
          kEndPunctuation.find(kc.back()) == absl::string_view::npos) {
        break;
      }
      kc.pop_back();
      pc.pop_back();
      key = Join(kc);
      piece = Join(pc);
    }
    return LookupLid(dictionary, key, piece).has_value();
  };
  std::vector<std::vector<size_t>> splits;  // the ends of the pieces
  std::vector<size_t> ends;
  auto search = [&](auto&& self, size_t k, size_t from) -> void {
    if (splits.size() > 1) return;
    if (k + 1 == keys.size()) {
      if (from < chars.size() && word(k, from, chars.size())) {
        splits.push_back(ends);
      }
      return;
    }
    for (size_t to = from + 1; to + (keys.size() - k - 1) <= chars.size();
         ++to) {
      if (!word(k, from, to)) continue;
      ends.push_back(to);
      self(self, k + 1, to);
      ends.pop_back();
    }
  };
  search(search, 0, 0);
  if (splits.size() != 1) return std::nullopt;
  std::vector<std::string> pieces;
  size_t from = 0;
  for (const size_t to : splits[0]) {
    std::string piece;
    for (size_t i = from; i < to; ++i) piece += chars[i];
    pieces.push_back(std::move(piece));
    from = to;
  }
  std::string last;
  for (size_t i = from; i < chars.size(); ++i) last += chars[i];
  pieces.push_back(std::move(last));
  return pieces;
}

// What wrote the characters [begin, begin + length) of the surface of
// `shown` (empty: the model, all of them, or not known).
std::vector<zenz::AppliedRef> AppliedOver(const CommitRecord::Shown& shown,
                                          size_t begin, size_t length) {
  if (shown.applied.size() != Util::CharsLen(shown.surface) ||
      begin + length > shown.applied.size()) {
    return {};
  }
  return std::vector<zenz::AppliedRef>(shown.applied.begin() + begin,
                                       shown.applied.begin() + begin + length);
}

// The entries of `applied` (per character of `original`) that a correction
// of `original` into `chosen` did not keep: those with a character in what
// differs, that is, after the characters the two start with and end with.
std::vector<zenz::AppliedRef> LostBy(
    const std::vector<std::string>& original,
    const std::vector<std::string>& chosen,
    const std::vector<zenz::AppliedRef>& applied,
    std::vector<std::pair<size_t, size_t>>* spans) {
  std::vector<zenz::AppliedRef> lost;
  if (applied.size() < original.size()) return lost;
  size_t head = 0;
  while (head < original.size() && head < chosen.size() &&
         original[head] == chosen[head]) {
    ++head;
  }
  size_t tail = 0;
  while (tail < original.size() - head && tail < chosen.size() - head &&
         original[original.size() - 1 - tail] ==
             chosen[chosen.size() - 1 - tail]) {
    ++tail;
  }
  const size_t end = original.size() - tail;  // [head, end) was changed
  for (size_t i = 0; i < original.size(); ++i) {
    const zenz::AppliedRef& unit = applied[i];
    if (unit == nullptr) continue;
    // Changed: inside the part that differs; where only something was
    // inserted (head == end), inside a unit's characters.
    const bool changed =
        head < end ? i >= head && i < end
                   : i > 0 && i == head && applied[i - 1] == unit;
    if (changed && std::find(lost.begin(), lost.end(), unit) == lost.end()) {
      lost.push_back(unit);
      // Where the unit's characters are (the run of the unit around `i`).
      size_t first = i, last = i + 1;
      while (first > 0 && applied[first - 1] == unit) --first;
      while (last < original.size() && applied[last] == unit) ++last;
      spans->push_back({first, last});
    }
  }
  return lost;
}

// What was shown, its spans cut at `cuts` (ascending positions in
// characters of its reading) where they fall inside them, as far as the
// alignment of the surface to the reading can cut them.
std::vector<Piece> CutShown(const CommitRecord& record,
                            const std::vector<size_t>& cuts,
                            const dictionary::DictionaryInterface& dictionary) {
  std::vector<Piece> pieces;
  size_t pos = 0;
  for (const CommitRecord::Shown& shown : record.shown) {
    const size_t length = Util::CharsLen(shown.reading);
    if (length == 0) continue;
    const size_t surface_chars = Util::CharsLen(shown.surface);
    const size_t end = pos + length;
    std::vector<std::string> keys;
    size_t from = pos;
    for (const size_t cut : cuts) {
      if (cut <= from || cut >= end) continue;
      keys.emplace_back(
          Util::Utf8SubString(shown.reading, from - pos, cut - from));
      from = cut;
    }
    keys.emplace_back(Util::Utf8SubString(shown.reading, from - pos));
    std::optional<std::vector<zenz::AlignedSpan>> aligned;
    if (keys.size() > 1) {
      aligned = zenz::AlignToSpans(shown.reading, shown.surface, keys);
    }
    if (aligned.has_value() && aligned->size() < keys.size()) {
      // Merged at a boundary the alignment cannot place: by the words.
      aligned.reset();
      if (const auto split =
              SplitByDictionary(keys, shown.surface, dictionary)) {
        std::vector<zenz::AlignedSpan> spans;
        for (size_t i = 0; i < keys.size(); ++i) {
          spans.push_back({keys[i], (*split)[i], {}, false});
        }
        aligned = std::move(spans);
      }
    }
    if (aligned.has_value()) {
      // The surface's characters, one for one (only their widths may
      // differ).
      size_t chars = 0;
      for (const zenz::AlignedSpan& a : *aligned) {
        chars += Util::CharsLen(a.value);
      }
      if (chars != surface_chars) aligned.reset();
    }
    if (!aligned.has_value()) {
      bool gated = false;
      const bool by_model =
          ByModel(shown, surface_chars, 0, surface_chars,
                  shown.surface == shown.reading, &gated);
      pieces.push_back({pos, end, shown.reading, shown.surface, by_model,
                        by_model && gated, AppliedOver(shown, 0, surface_chars)});
    } else {
      size_t r = pos;  // in the reading
      size_t v = 0;    // in the surface
      for (const zenz::AlignedSpan& a : *aligned) {
        const size_t key_chars = Util::CharsLen(a.key);
        const size_t value_chars = Util::CharsLen(a.value);
        const std::string key(
            Util::Utf8SubString(shown.reading, r - pos, key_chars));
        const std::string value(
            Util::Utf8SubString(shown.surface, v, value_chars));
        bool gated = false;
        const bool by_model = ByModel(shown, surface_chars, v, value_chars,
                                      value == key, &gated);
        pieces.push_back({r, r + key_chars, key, value, by_model,
                          by_model && gated, AppliedOver(shown, v, value_chars)});
        r += key_chars;
        v += value_chars;
      }
    }
    pos = end;
  }
  return pieces;
}

// The characters of the longest run of function words (zenz::
// IsFunctionWordsOnly, the list of §5's right context) that `original`,
// `chosen` and `reading` all end with, after which a word is left: the
// rest of the reading with the rest of `original` or of `chosen` is in
// `dictionary` (LookupLid), and the whole is not (with either surface);
// each side keeps a character. 0: none.
size_t FunctionWordsTail(const std::vector<std::string>& original,
                         const std::vector<std::string>& chosen,
                         const std::vector<std::string>& reading,
                         const dictionary::DictionaryInterface& dictionary) {
  const size_t most =
      std::min({original.size(), chosen.size(), reading.size()});
  std::vector<size_t> runs;  // shortest first
  std::string tail;
  for (size_t n = 1; n < most; ++n) {
    const std::string& ch = original[original.size() - n];
    if (chosen[chosen.size() - n] != ch || reading[reading.size() - n] != ch) {
      break;
    }
    tail.insert(0, ch);
    if (zenz::IsFunctionWordsOnly(tail)) runs.push_back(n);
  }
  auto head = [](const std::vector<std::string>& chars, size_t n) {
    return Join(std::vector<std::string>(chars.begin(), chars.end() - n));
  };
  auto is_word = [&](size_t n) {
    const std::string key = head(reading, n);
    return LookupLid(dictionary, key, head(original, n)).has_value() ||
           LookupLid(dictionary, key, head(chosen, n)).has_value();
  };
  // A word as a whole keeps them (全て).
  if (runs.empty() || is_word(0)) return 0;
  for (auto it = runs.rbegin(); it != runs.rend(); ++it) {
    if (is_word(*it)) return *it;
  }
  return 0;
}

// The text of `s` from character `from` for `count` characters (to the end:
// none given).
std::string Chars(const std::string& s, size_t from,
                  size_t count = std::string::npos) {
  return std::string(count == std::string::npos
                         ? Util::Utf8SubString(s, from)
                         : Util::Utf8SubString(s, from, count));
}

// What the shown pieces and the committed spans, over the same reading,
// cannot be told apart by: where a piece of several characters has a
// committed span's boundary inside it (the alignment of the surface to the
// reading merges a run of kanji: 自動化な漢字変換 of じどう|かなかんじ|へんかん),
// no boundary of the one is a boundary of the other from there to the next
// that both have: a group. Where the committed spans of such a group start
// and end with the same text as what was shown, those are left out (自動 and
// 変換), the rest of the group is one piece and one span: the correction
// (化な漢字 > かな漢字). Else all of the group is. Groups with a piece or a
// span of one character, and those whose spans each cover whole pieces, are
// left to the pieces as they are.
void Reconcile(std::vector<Piece>& pieces, std::vector<Span>& spans) {
  std::vector<Piece> out_pieces;
  std::vector<Span> out_spans;
  size_t ip = 0;
  for (size_t is = 0; is < spans.size();) {
    while (ip < pieces.size() && pieces[ip].end <= spans[is].begin) {
      out_pieces.push_back(pieces[ip++]);
    }
    // The group: the two partitions of the reading up to a boundary both
    // have.
    size_t js = is, jp = ip;
    bool grouped = ip < pieces.size() && pieces[ip].begin == spans[is].begin;
    while (grouped && spans[js].end != pieces[jp].end) {
      if (spans[js].end < pieces[jp].end) {
        grouped = ++js < spans.size();
      } else {
        grouped = ++jp < pieces.size();
      }
    }
    // Only where the user chose all of it (a candidate of the whole): the
    // editor shows the part of a cut inside a run of kanji in kana, which
    // the user did not choose.
    bool all_chosen = grouped;
    for (size_t k = is; grouped && k <= js; ++k) {
      all_chosen = all_chosen && spans[k].chosen;
    }
    const bool plain = !grouped || !all_chosen || (js == is && jp == ip) ||
                       (jp == ip && Util::CharsLen(pieces[ip].surface) < 2);
    if (plain) {
      out_spans.push_back(spans[is++]);
      continue;
    }
    // The group is [begin, end): pieces ip..jp, spans is..js.
    const size_t begin = spans[is].begin;
    const size_t end = spans[js].end;
    std::string reading, shown, chosen;
    for (size_t k = ip; k <= jp; ++k) {
      reading += pieces[k].reading;
      shown += pieces[k].surface;
    }
    bool any_chosen = false;
    // The widths of the chosen text of the group.
    std::vector<zen::form::FormRecord::Run> chosen_runs;
    for (size_t k = is; k <= js; ++k) {
      for (const auto& run : spans[k].forms.runs()) {
        const size_t at = Util::CharsLen(chosen);
        chosen_runs.push_back({at + run.begin, at + run.end});
      }
      chosen += spans[k].surface;
      any_chosen = any_chosen || spans[k].chosen;
    }
    const zen::form::FormRecord chosen_forms =
        zen::form::FormRecord::FromRuns(std::move(chosen_runs));
    // The text of the pieces / the spans up to a reading position that is
    // a boundary of them: nullopt where it is not.
    auto spans_to = [&](size_t x) -> std::optional<std::string> {
      std::string text;
      for (size_t k = is; k <= js; ++k) {
        if (spans[k].end > x) return std::nullopt;
        text += spans[k].surface;
        if (spans[k].end == x) return text;
      }
      return std::nullopt;
    };
    auto pieces_to = [&](size_t x) -> std::optional<std::string> {
      std::string text;
      for (size_t k = ip; k <= jp; ++k) {
        if (pieces[k].end > x) return std::nullopt;
        text += pieces[k].surface;
        if (pieces[k].end == x) return text;
      }
      return std::nullopt;
    };
    std::vector<size_t> inner;
    for (size_t k = is; k < js; ++k) inner.push_back(spans[k].end);
    for (size_t k = ip; k < jp; ++k) inner.push_back(pieces[k].end);
    std::sort(inner.begin(), inner.end());
    inner.erase(std::unique(inner.begin(), inner.end()), inner.end());
    // A text both have at the start, up to `x`, and at the end from `x`.
    auto head = [&](size_t x) -> std::optional<size_t> {
      if (const auto text = spans_to(x); text.has_value()) {
        if (!text->empty() && absl::StartsWith(shown, *text)) {
          return Util::CharsLen(*text);
        }
      }
      if (const auto text = pieces_to(x); text.has_value()) {
        if (!text->empty() && absl::StartsWith(chosen, *text)) {
          return Util::CharsLen(*text);
        }
      }
      return std::nullopt;
    };
    auto tail = [&](size_t x) -> std::optional<size_t> {
      std::string text;
      for (size_t k = js + 1; k-- > is;) {
        if (spans[k].begin < x) break;
        text = spans[k].surface + text;
        if (spans[k].begin == x) {
          if (!text.empty() && absl::EndsWith(shown, text)) {
            return Util::CharsLen(text);
          }
          break;
        }
      }
      text.clear();
      for (size_t k = jp + 1; k-- > ip;) {
        if (pieces[k].begin < x) break;
        text = pieces[k].surface + text;
        if (pieces[k].begin == x) {
          if (!text.empty() && absl::EndsWith(chosen, text)) {
            return Util::CharsLen(text);
          }
          break;
        }
      }
      return std::nullopt;
    };
    size_t cut_begin = begin, head_chars = 0;
    size_t cut_end = end, tail_chars = 0;
    for (const size_t x : inner) {
      if (const auto n = head(x); n.has_value()) {
        cut_begin = x;
        head_chars = *n;
      }
    }
    for (auto it = inner.rbegin(); it != inner.rend(); ++it) {
      if (*it <= cut_begin) break;
      if (const auto n = tail(*it); n.has_value()) {
        cut_end = *it;
        tail_chars = *n;
      }
    }
    // What is left must still be a reading to learn (Classifier).
    while (cut_end - cut_begin < 2 && (cut_begin > begin || cut_end < end)) {
      if (cut_end < end) {
        cut_end = end;
        tail_chars = 0;
      } else {
        cut_begin = begin;
        head_chars = 0;
      }
    }
    if (cut_end - cut_begin < 2) {
      cut_begin = begin;
      head_chars = 0;
      cut_end = end;
      tail_chars = 0;
    }
    const size_t shown_chars = Util::CharsLen(shown);
    const size_t chosen_chars = Util::CharsLen(chosen);
    if (head_chars + tail_chars >= shown_chars ||
        head_chars + tail_chars >= chosen_chars) {
      cut_begin = begin;
      head_chars = 0;
      cut_end = end;
      tail_chars = 0;
    }
    // The pieces and the spans of the three parts.
    // What wrote each character of the shown text of the group (null where
    // nothing did): a part keeps the units of its characters (a loss is
    // counted for them, §5.2).
    std::vector<zenz::AppliedRef> shown_applied;
    for (size_t k = ip; k <= jp; ++k) {
      const size_t chars = Util::CharsLen(pieces[k].surface);
      shown_applied.resize(shown_applied.size() + chars);
      if (pieces[k].applied.size() == chars) {
        std::copy(pieces[k].applied.begin(), pieces[k].applied.end(),
                  shown_applied.end() - chars);
      }
    }
    auto part_piece = [&](size_t from, size_t to, std::string surface,
                          size_t first_char) {
      Piece piece;
      const size_t chars = Util::CharsLen(surface);
      if (first_char + chars <= shown_applied.size()) {
        piece.applied.assign(shown_applied.begin() + first_char,
                             shown_applied.begin() + first_char + chars);
        if (std::none_of(piece.applied.begin(), piece.applied.end(),
                         [](const zenz::AppliedRef& u) { return u != nullptr; })) {
          piece.applied.clear();
        }
      }
      piece.begin = from;
      piece.end = to;
      piece.reading = Chars(reading, from - begin, to - from);
      piece.surface = std::move(surface);
      piece.by_model = true;
      for (size_t k = ip; k <= jp; ++k) {
        if (pieces[k].end <= from || pieces[k].begin >= to) continue;
        piece.by_model = piece.by_model && pieces[k].by_model;
        piece.gated = piece.gated || pieces[k].gated;
      }
      return piece;
    };
    // `first_char`: where the surface starts in the chosen text of the
    // group, for its widths.
    auto part_span = [&](size_t from, size_t to, std::string surface,
                         size_t first_char) {
      const size_t chars = Util::CharsLen(surface);
      return Span{from, to, Chars(reading, from - begin, to - from),
                  std::move(surface), any_chosen,
                  chosen_forms.Slice(first_char, first_char + chars)};
    };
    if (cut_begin > begin) {
      const std::string text = Chars(shown, 0, head_chars);
      out_pieces.push_back(part_piece(begin, cut_begin, text, 0));
      Span unchanged = part_span(begin, cut_begin, text, 0);
      unchanged.chosen = false;
      out_spans.push_back(std::move(unchanged));
    }
    out_pieces.push_back(part_piece(
        cut_begin, cut_end,
        Chars(shown, head_chars, shown_chars - head_chars - tail_chars),
        head_chars));
    out_spans.push_back(part_span(
        cut_begin, cut_end,
        Chars(chosen, head_chars, chosen_chars - head_chars - tail_chars),
        head_chars));
    if (cut_end < end) {
      const std::string text = Chars(shown, shown_chars - tail_chars);
      out_pieces.push_back(
          part_piece(cut_end, end, text, shown_chars - tail_chars));
      Span unchanged = part_span(cut_end, end, text, chosen_chars - tail_chars);
      unchanged.chosen = false;
      out_spans.push_back(std::move(unchanged));
    }
    is = js + 1;
    ip = jp + 1;
  }
  while (ip < pieces.size()) out_pieces.push_back(pieces[ip++]);
  pieces = std::move(out_pieces);
  spans = std::move(out_spans);
}

}  // namespace

std::vector<Correction> DetectCorrections(
    const CommitRecord& record,
    const dictionary::DictionaryInterface& dictionary) {
  // Where the committed spans start and end in the reading of what was
  // shown.
  std::vector<size_t> cuts = {record.shown_offset};
  std::vector<Span> spans;
  size_t pos = record.shown_offset;
  for (const CommitRecord::Committed& c : record.committed) {
    const size_t length = Util::CharsLen(c.reading);
    spans.push_back(
        {pos, pos + length, c.reading, c.surface, c.chosen, c.forms});
    pos += length;
    cuts.push_back(pos);
  }
  std::vector<Piece> pieces = CutShown(record, cuts, dictionary);
  Reconcile(pieces, spans);

  // The widths of S0 (CommitRecord::Shown::forms) by character of the whole
  // surface, usable where the pieces are S0's surface cut and nothing else.
  zen::form::FormRecord shown_forms;
  bool forms_usable = true;
  {
    std::string shown_surface, pieces_surface;
    std::vector<zen::form::FormRecord::Run> runs;
    size_t at = 0;
    for (const CommitRecord::Shown& shown : record.shown) {
      for (const auto& run : shown.forms.runs()) {
        runs.push_back({at + run.begin, at + run.end});
      }
      shown_surface += shown.surface;
      at += Util::CharsLen(shown.surface);
    }
    for (const Piece& piece : pieces) pieces_surface += piece.surface;
    forms_usable = shown_surface == pieces_surface;
    shown_forms = zen::form::FormRecord::FromRuns(std::move(runs));
  }

  // The surfaces committed before, for the left context: the history where
  // the text before the input still ends with it.
  std::vector<std::string> before;
  const std::vector<std::string>& history = record.history;
  if (!history.empty() && !history.back().empty() &&
      absl::EndsWith(record.preceding_text, history.back())) {
    if (history.size() >= 2 && !history[history.size() - 2].empty() &&
        absl::EndsWith(record.preceding_text,
                       absl::StrCat(history[history.size() - 2],
                                    history.back()))) {
      before.push_back(history[history.size() - 2]);
    }
    before.push_back(history.back());
  }

  std::vector<Correction> corrections;
  for (size_t i = 0; i < spans.size(); ++i) {
    const Span& committed = spans[i];
    const size_t begin = committed.begin;
    const size_t end = committed.end;
    std::optional<std::string> original;
    std::vector<zenz::AppliedRef> original_applied;
    zen::form::FormRecord original_forms;
    bool gated = false;
    if (committed.chosen && begin < end) {
      // What was shown over the same reading: whole pieces, all the
      // model's.
      std::string reading, surface;
      std::vector<zenz::AppliedRef> applied;  // per character of `surface`
      bool by_model = true;
      size_t at = begin;
      size_t surface_begin = 0;  // where the first piece starts in S0
      bool began = false;
      for (const Piece& piece : pieces) {
        if (piece.end <= begin) {
          surface_begin += Util::CharsLen(piece.surface);
          continue;
        }
        began = true;
        if (piece.begin != at || piece.end > end) break;
        reading += piece.reading;
        surface += piece.surface;
        applied.resize(Util::CharsLen(surface));
        std::copy(piece.applied.begin(), piece.applied.end(),
                  applied.end() - piece.applied.size());
        by_model = by_model && piece.by_model;
        gated = gated || piece.gated;
        at = piece.end;
        if (at == end) break;
      }
      if (at == end && by_model && reading == committed.reading) {
        if (forms_usable && began) {
          original_forms = shown_forms.Slice(
              surface_begin, surface_begin + Util::CharsLen(surface));
        }
        original = std::move(surface);
        original_applied = std::move(applied);
      }
    }
    // The widths of the committed surface, of the same text as what was
    // shown: only that is a form-only correction (a canonical text that
    // changed is a correction of the content, whatever its widths).
    const bool form_only = original.has_value() && forms_usable &&
                           committed.chosen &&
                           *original == committed.surface &&
                           original_forms != committed.forms;
    if (original.has_value() && (*original != committed.surface || form_only)) {
      // Only what differs: the longest run of function words both end
      // with that the reading ends with too, after a word, is left out and
      // starts the right context (never okurigana, never a part of a word,
      // never what they start with).
      std::vector<std::string> o = Util::SplitStringToUtf8Chars(*original);
      std::vector<std::string> c =
          Util::SplitStringToUtf8Chars(committed.surface);
      std::vector<std::string> r =
          Util::SplitStringToUtf8Chars(committed.reading);
      const size_t n = FunctionWordsTail(o, c, r, dictionary);
      const std::string tail = Join(
          std::vector<std::string>(r.end() - n, r.end()));
      o.resize(o.size() - n);
      c.resize(c.size() - n);
      r.resize(r.size() - n);

      Correction correction;
      correction.reading = Join(r);
      correction.original = Join(o);
      correction.chosen = Join(c);
      correction.original_forms = original_forms.Slice(0, o.size());
      correction.chosen_forms = committed.forms.Slice(0, c.size());
      if (correction.original == correction.chosen &&
          correction.original_forms == correction.chosen_forms) {
        // The widths that differ were in the function words left out.
        before.push_back(committed.surface);
        continue;
      }
      correction.unconverted = gated;
      std::vector<std::pair<size_t, size_t>> lost_at;
      correction.lost = LostBy(o, c, original_applied, &lost_at);
      if (!before.empty()) correction.context.left = before.back();
      if (before.size() >= 2) {
        correction.context.left2 = before[before.size() - 2];
      }
      // What follows in the reading, as far as the context reaches: the
      // spans after this one, then the next one beyond the record.
      correction.context.right = tail;
      for (size_t k = i + 1; k < spans.size(); ++k) {
        correction.context.right += spans[k].reading;
      }
      correction.context.right += record.following;
      // Up to kMaxRightChars characters of what followed; nothing: the end
      // of the text (ctx-learn).
      {
        std::vector<std::string> rc =
            Util::SplitStringToUtf8Chars(correction.context.right);
        if (rc.size() > kMaxRightChars) {
          rc.resize(kMaxRightChars);
          correction.context.right = Join(rc);
        }
        correction.context.right_end = correction.context.right.empty();
      }
      correction.source = record.source;
      // The sentence shown, and with this correction alone made, whole
      // pieces being replaced (the same ones that made `original`).
      {
        bool replaced = false;
        for (const CommitRecord::Shown& shown : record.shown) {
          correction.sentence_reading += shown.reading;
        }
        for (const Piece& piece : pieces) {
          correction.sentence_original += piece.surface;
          if (piece.begin >= begin && piece.end <= end) {
            if (!replaced) correction.sentence_corrected += committed.surface;
            replaced = true;
          } else {
            correction.sentence_corrected += piece.surface;
          }
        }
        correction.sentence_left = record.preceding_text;
      }
      // The bag of the sentence (the context tree): the words of the whole
      // reading, what follows the committed text too, that the unit's own
      // reading is not (zenz_learning.md section 10.3).
      correction.context.words = zenz::ReadingGrams(
          correction.sentence_reading + record.following, correction.reading,
          zenz::learning_policy::kMaxWords);
      // A unit's loss is counted where the unit wrote: in its own context
      // (what stands before it, what follows its reading), the one its win
      // was counted in, not that of the correction around it (§5.2).
      for (size_t u = 0; u < lost_at.size(); ++u) {
        const auto& [first, last] = lost_at[u];
        zenz::LearnedContext context = correction.context;
        // The bag of the sentence without the reading of the unit that
        // lost (its context is its own: the bag its win was counted with).
        context.words = zenz::ReadingGrams(
            correction.sentence_reading + record.following,
            correction.lost[u]->reading, zenz::learning_policy::kMaxWords);
        if (r.size() == o.size()) {
          std::vector<std::string> after(r.begin() + last, r.end());
          std::vector<std::string> rc = Util::SplitStringToUtf8Chars(
              Join(after) + correction.context.right);
          if (rc.size() > kMaxRightChars) rc.resize(kMaxRightChars);
          context.right = Join(rc);
          context.right_end = context.right.empty();
          if (first > 0) {
            context.left = Join(
                std::vector<std::string>(o.begin(), o.begin() + first));
            context.left2 = before.empty() ? "" : before.back();
          }
        }
        correction.lost_context.push_back(std::move(context));
      }
      corrections.push_back(std::move(correction));
    }
    before.push_back(committed.surface);
  }
  return corrections;
}

}  // namespace mozc::zen
