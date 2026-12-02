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

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/strings/japanese.h"
#include "base/util.h"
#include "engine/commit_record.h"
#include "zen/learning/learned_store.h"
#include "zenz/reading_alignment.h"

namespace mozc::zen {
namespace {

using ::mozc::engine::CommitRecord;

// A part of what was shown, over the characters [begin, end) of its
// reading.
struct Piece {
  size_t begin = 0;
  size_t end = 0;
  std::string reading;
  std::string surface;
  bool by_model = false;
};

// Whether the characters [begin, begin + length) of the surface of `shown`
// (of `surface_chars` characters) are all the model's.
bool ByModel(const CommitRecord::Shown& shown, size_t surface_chars,
             size_t begin, size_t length) {
  if (shown.by_model.size() != surface_chars) return false;
  for (size_t i = begin; i < begin + length; ++i) {
    if (!shown.by_model[i]) return false;
  }
  return true;
}

// What was shown, its spans cut at `cuts` (ascending positions in
// characters of its reading) where they fall inside them, as far as the
// alignment of the surface to the reading can cut them.
std::vector<Piece> CutShown(const CommitRecord& record,
                            const std::vector<size_t>& cuts) {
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
      pieces.push_back({pos, end, shown.reading, shown.surface,
                        ByModel(shown, surface_chars, 0, surface_chars)});
    } else {
      size_t r = pos;  // in the reading
      size_t v = 0;    // in the surface
      for (const zenz::AlignedSpan& a : *aligned) {
        const size_t key_chars = Util::CharsLen(a.key);
        const size_t value_chars = Util::CharsLen(a.value);
        pieces.push_back(
            {r, r + key_chars,
             std::string(
                 Util::Utf8SubString(shown.reading, r - pos, key_chars)),
             std::string(Util::Utf8SubString(shown.surface, v, value_chars)),
             ByModel(shown, surface_chars, v, value_chars)});
        r += key_chars;
        v += value_chars;
      }
    }
    pos = end;
  }
  return pieces;
}

bool IsKana(absl::string_view c) {
  const Util::ScriptType type = Util::GetScriptType(c);
  return type == Util::HIRAGANA || type == Util::KATAKANA;
}

// Whether the surfaces' characters `a` and `b` are the same kana, which is
// the reading's character `r` too.
bool SharedKana(absl::string_view a, absl::string_view b,
                absl::string_view r) {
  return a == b && IsKana(a) &&
         japanese::KatakanaToHiragana(a) == japanese::KatakanaToHiragana(r);
}

std::string Join(const std::vector<std::string>& chars) {
  std::string out;
  for (const std::string& c : chars) out += c;
  return out;
}

}  // namespace

std::vector<Correction> DetectCorrections(const CommitRecord& record) {
  // Where the committed spans start and end in the reading of what was
  // shown.
  std::vector<size_t> cuts = {record.shown_offset};
  size_t pos = record.shown_offset;
  for (const CommitRecord::Committed& c : record.committed) {
    pos += Util::CharsLen(c.reading);
    cuts.push_back(pos);
  }
  const std::vector<Piece> pieces = CutShown(record, cuts);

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
  for (size_t i = 0; i < record.committed.size(); ++i) {
    const CommitRecord::Committed& committed = record.committed[i];
    const size_t begin = cuts[i];
    const size_t end = cuts[i + 1];
    std::optional<std::string> original;
    if (committed.chosen && begin < end) {
      // What was shown over the same reading: whole pieces, all the
      // model's.
      std::string reading, surface;
      bool by_model = true;
      size_t at = begin;
      for (const Piece& piece : pieces) {
        if (piece.end <= begin) continue;
        if (piece.begin != at || piece.end > end) break;
        reading += piece.reading;
        surface += piece.surface;
        by_model = by_model && piece.by_model;
        at = piece.end;
        if (at == end) break;
      }
      if (at == end && by_model && reading == committed.reading) {
        original = std::move(surface);
      }
    }
    if (original.has_value() && *original != committed.surface) {
      // Only what differs: the kana both end (start) with that the reading
      // ends (starts) with too are left out; those at the end start the
      // right context.
      std::vector<std::string> o = Util::SplitStringToUtf8Chars(*original);
      std::vector<std::string> c =
          Util::SplitStringToUtf8Chars(committed.surface);
      std::vector<std::string> r =
          Util::SplitStringToUtf8Chars(committed.reading);
      std::string tail;
      while (o.size() > 1 && c.size() > 1 && r.size() > 1 &&
             SharedKana(o.back(), c.back(), r.back())) {
        tail.insert(0, r.back());
        o.pop_back();
        c.pop_back();
        r.pop_back();
      }
      size_t head = 0;
      while (o.size() - head > 1 && c.size() - head > 1 &&
             r.size() - head > 1 && SharedKana(o[head], c[head], r[head])) {
        ++head;
      }
      o.erase(o.begin(), o.begin() + head);
      c.erase(c.begin(), c.begin() + head);
      r.erase(r.begin(), r.begin() + head);

      Correction correction;
      correction.reading = Join(r);
      correction.original = Join(o);
      correction.chosen = Join(c);
      if (!before.empty()) correction.context.left = before.back();
      if (before.size() >= 2) {
        correction.context.left2 = before[before.size() - 2];
      }
      correction.context.right =
          tail + (i + 1 < record.committed.size()
                      ? record.committed[i + 1].reading
                      : record.following);
      correction.source = record.source;
      corrections.push_back(std::move(correction));
    }
    before.push_back(committed.surface);
  }
  return corrections;
}

}  // namespace mozc::zen
