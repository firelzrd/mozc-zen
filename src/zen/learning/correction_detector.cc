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
#include "zen/learning/classifier.h"
#include "zen/learning/learned_store.h"
#include "zenz/learned_bias.h"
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
};

// Whether the characters [begin, begin + length) of the surface of `shown`
// (of `surface_chars` characters) are all the model's (not speech
// recognition's, not a user dictionary word's, ...).
bool ByModel(const CommitRecord::Shown& shown, size_t surface_chars,
             size_t begin, size_t length) {
  if (shown.writer.size() != surface_chars) return false;
  for (size_t i = begin; i < begin + length; ++i) {
    if (shown.writer[i] != live::Writer::kModel) return false;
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

}  // namespace

std::vector<Correction> DetectCorrections(
    const CommitRecord& record,
    const dictionary::DictionaryInterface& dictionary) {
  // Where the committed spans start and end in the reading of what was
  // shown.
  std::vector<size_t> cuts = {record.shown_offset};
  size_t pos = record.shown_offset;
  for (const CommitRecord::Committed& c : record.committed) {
    pos += Util::CharsLen(c.reading);
    cuts.push_back(pos);
  }
  const std::vector<Piece> pieces = CutShown(record, cuts, dictionary);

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
      if (!before.empty()) correction.context.left = before.back();
      if (before.size() >= 2) {
        correction.context.left2 = before[before.size() - 2];
      }
      correction.context.right =
          tail + (i + 1 < record.committed.size()
                      ? record.committed[i + 1].reading
                      : record.following);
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
      corrections.push_back(std::move(correction));
    }
    before.push_back(committed.surface);
  }
  return corrections;
}

}  // namespace mozc::zen
