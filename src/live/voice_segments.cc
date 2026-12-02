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


#include "live/voice_segments.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "base/strings/unicode.h"
#include "base/util.h"

namespace mozc {
namespace live {
namespace {

using Role = VoicePiece::Role;

bool AllReadable(const std::string& reading) {
  if (reading.empty()) return false;
  for (const char32_t c : Utf8AsChars32(reading)) {
    if (!IsReadable(c)) return false;
  }
  return true;
}

// Latin letters, digits and emoji, which are opaque whatever the reverse
// conversion reads them as (it reads ABC as えいびーしー, 2024 as
// にぜろによん).
bool HasLatinOrDigits(const std::string& surface) {
  for (const char32_t c : Utf8AsChars32(surface)) {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z') || (c >= 0xFF10 && c <= 0xFF19) ||
        (c >= 0xFF21 && c <= 0xFF3A) || (c >= 0xFF41 && c <= 0xFF5A) ||
        (c >= 0x1F000 && c <= 0x1FAFF) || (c >= 0x2600 && c <= 0x27BF)) {
      return true;
    }
  }
  return false;
}

// A piece, opaque if its reading cannot be read.
VoicePiece MakePiece(std::string surface, std::string reading, Role role,
                     bool phrase_start) {
  if (!AllReadable(reading) || HasLatinOrDigits(surface)) {
    reading = surface;
    role = Role::kOpaque;
  }
  return {std::move(surface), std::move(reading), role, phrase_start};
}

// The pieces of one phrase: its content and function words where the
// content word is known (a prefix of both, and both or neither all of the
// phrase), else the phrase as one piece that ends no word.
void AddPhrase(const ReversePhrase& phrase, std::vector<VoicePiece>& pieces) {
  const std::string& s = phrase.surface;
  const std::string& r = phrase.reading;
  const std::string& cs = phrase.content_surface;
  const std::string& cr = phrase.content_reading;
  const bool known = !cs.empty() && !cr.empty() && absl::StartsWith(s, cs) &&
                     absl::StartsWith(r, cr) &&
                     (cs.size() == s.size()) == (cr.size() == r.size());
  if (!known) {
    pieces.push_back(MakePiece(s, r, Role::kFunction, true));
    return;
  }
  pieces.push_back(MakePiece(cs, cr, Role::kContent, true));
  if (cs.size() < s.size()) {
    pieces.push_back(MakePiece(s.substr(cs.size()), r.substr(cr.size()),
                               Role::kFunction, false));
  }
}

std::string Joined(const std::vector<VoicePiece>& pieces, size_t begin,
                   size_t end, bool reading) {
  std::string out;
  for (size_t i = begin; i < end && i < pieces.size(); ++i) {
    out += reading ? pieces[i].reading : pieces[i].surface;
  }
  return out;
}

bool Applies(const UserWord& word) {
  return !word.suggestion_only && !word.reading.empty() &&
         (word.priority == WordPriority::kMid ||
          word.priority == WordPriority::kHigh);
}

}  // namespace

bool IsReadable(const char32_t c) {
  if (c >= 0x3041 && c <= 0x309F) return true;  // hiragana
  if (c == 0x30FC || c == 0x30FB) return true;  // ー ・
  // Japanese punctuation and brackets (、。「」〜 ..., not 々〆〇).
  if ((c >= 0x3000 && c <= 0x3004) || (c >= 0x3008 && c <= 0x301F) ||
      c == 0x3030) {
    return true;
  }
  // Full-width symbols (not letters or digits) and the half-width
  // Japanese punctuation.
  if ((c >= 0xFF01 && c <= 0xFF0F) || (c >= 0xFF1A && c <= 0xFF20) ||
      (c >= 0xFF3B && c <= 0xFF40) || (c >= 0xFF5B && c <= 0xFF65)) {
    return true;
  }
  return c == 0x2025 || c == 0x2026;  // ‥ …
}

bool AlignedText::IsWordStart(const size_t boundary) const {
  return boundary < pieces.size() && pieces[boundary].phrase_start;
}

bool AlignedText::IsWordEnd(const size_t boundary) const {
  return boundary > 0 && boundary <= pieces.size() &&
         pieces[boundary - 1].role == Role::kContent;
}

AlignedText AlignReverse(const std::string& text,
                         const ReverseConversion& reverse) {
  AlignedText aligned;
  aligned.surface = text;
  if (text.empty()) return aligned;
  const std::optional<std::vector<ReversePhrase>> phrases = reverse(text);
  std::string surfaces;
  if (phrases.has_value()) {
    for (const ReversePhrase& phrase : *phrases) {
      if (phrase.surface.empty()) {
        surfaces.clear();
        break;
      }
      surfaces += phrase.surface;
      AddPhrase(phrase, aligned.pieces);
    }
  }
  if (surfaces != text) {
    // Failed (or not of T): as now, read as written, all of it one piece.
    aligned.pieces = {{text, text, Role::kOpaque, true}};
  }
  aligned.reading = Joined(aligned.pieces, 0, aligned.pieces.size(), true);
  return aligned;
}

std::vector<WordMatch> MatchUserWords(const AlignedText& text,
                                      const UserWordLookup& words) {
  std::vector<WordMatch> matches;
  const std::vector<VoicePiece>& pieces = text.pieces;
  size_t begin = 0;
  while (begin < pieces.size()) {
    if (!text.IsWordStart(begin) || pieces[begin].role == Role::kOpaque) {
      ++begin;
      continue;
    }
    // The reading up to the first opaque piece, and where each boundary is
    // in it (bytes).
    std::string reading;
    std::vector<size_t> ends;  // ends[k]: boundary begin + 1 + k
    for (size_t i = begin; i < pieces.size(); ++i) {
      if (pieces[i].role == Role::kOpaque) break;
      reading += pieces[i].reading;
      ends.push_back(reading.size());
    }
    std::optional<WordMatch> best;
    size_t best_chars = 0;
    for (const UserWord& word : words.LookupPrefix(reading)) {
      if (!Applies(word) || !absl::StartsWith(reading, word.reading)) continue;
      size_t end = 0;  // the boundary where the word's reading ends
      for (size_t k = 0; k < ends.size(); ++k) {
        if (ends[k] == word.reading.size()) end = begin + 1 + k;
      }
      if (end == 0 || !text.IsWordEnd(end)) continue;
      const size_t chars = Util::CharsLen(word.reading);
      if (best.has_value()) {
        // The longest; then 高; then as T writes it; then the first.
        if (chars != best_chars) {
          if (chars < best_chars) continue;
        } else if (word.priority != best->word.priority) {
          if (word.priority != WordPriority::kHigh) continue;
        } else {
          const std::string asr = Joined(pieces, begin, end, false);
          if (best->word.surface == asr || word.surface != asr) continue;
        }
      }
      best = WordMatch{begin, end, word};
      best_chars = chars;
    }
    if (!best.has_value()) {
      ++begin;
      continue;
    }
    begin = best->end;
    matches.push_back(*std::move(best));
  }
  return matches;
}

std::vector<VoiceSegment> SegmentVoice(const AlignedText& text,
                                       const std::vector<WordMatch>& matches) {
  std::vector<VoiceSegment> segments;
  const std::vector<VoicePiece>& pieces = text.pieces;
  // The pieces [from, to) cut at the phrases, an opaque piece on its own.
  auto add_rest = [&](size_t from, const size_t to) {
    std::optional<VoiceSegment> open;
    auto close = [&] {
      if (open.has_value()) segments.push_back(*std::move(open));
      open.reset();
    };
    for (size_t i = from; i < to && i < pieces.size(); ++i) {
      const VoicePiece& piece = pieces[i];
      if (piece.role == Role::kOpaque) {
        close();
        segments.push_back({piece.reading, piece.surface, piece.surface,
                            VoiceSegment::Kind::kOpaque});
        continue;
      }
      if (piece.phrase_start) close();
      if (!open.has_value()) open = VoiceSegment{};
      open->reading += piece.reading;
      open->surface += piece.surface;
      open->asr += piece.surface;
    }
    close();
  };
  size_t done = 0;
  for (const WordMatch& match : matches) {
    if (match.begin < done || match.end <= match.begin ||
        match.end > pieces.size()) {
      continue;  // not of these pieces
    }
    add_rest(done, match.begin);
    VoiceSegment word;
    word.reading = Joined(pieces, match.begin, match.end, true);
    word.surface = match.word.surface;
    word.asr = Joined(pieces, match.begin, match.end, false);
    word.kind = VoiceSegment::Kind::kWord;
    word.word_priority = match.word.priority;
    segments.push_back(std::move(word));
    done = match.end;
  }
  add_rest(done, pieces.size());
  return segments;
}

std::vector<VoiceSegment> VoiceSegments(const std::string& text,
                                        const ReverseConversion& reverse,
                                        const UserWordLookup& words) {
  const AlignedText aligned = AlignReverse(text, reverse);
  return SegmentVoice(aligned, MatchUserWords(aligned, words));
}

std::string CheckVoiceSegments(const std::string& text,
                               const AlignedText& aligned,
                               const std::vector<VoiceSegment>& segments,
                               const UserWordLookup& words) {
  using Kind = VoiceSegment::Kind;
  // Where each boundary is in T (bytes).
  std::vector<size_t> boundaries = {0};
  for (const VoicePiece& piece : aligned.pieces) {
    boundaries.push_back(boundaries.back() + piece.surface.size());
  }
  auto boundary_at = [&](size_t offset) -> std::optional<size_t> {
    for (size_t i = 0; i < boundaries.size(); ++i) {
      if (boundaries[i] == offset) return i;
    }
    return std::nullopt;
  };
  std::string reading, asr;
  for (const VoiceSegment& segment : segments) {
    if (segment.reading.empty() || segment.asr.empty()) {
      return "an empty segment";
    }
    if (segment.kind != Kind::kWord && segment.surface != segment.asr) {
      return absl::StrCat("V2: ", segment.surface, " is shown for ",
                          segment.asr);
    }
    if (segment.kind == Kind::kWord) {
      // V3: in the dictionary with 中 or 高, on a word start and end.
      if (segment.word_priority != WordPriority::kMid &&
          segment.word_priority != WordPriority::kHigh) {
        return absl::StrCat("V3: ", segment.surface, " is not 中 or 高");
      }
      bool found = false;
      for (const UserWord& word : words.LookupPrefix(segment.reading)) {
        found = found || (word.reading == segment.reading &&
                          word.surface == segment.surface &&
                          word.priority == segment.word_priority &&
                          Applies(word));
      }
      if (!found) {
        return absl::StrCat("V3: ", segment.reading, " ", segment.surface,
                            " is not in the dictionary");
      }
      const std::optional<size_t> begin = boundary_at(asr.size());
      const std::optional<size_t> end =
          boundary_at(asr.size() + segment.asr.size());
      if (!begin.has_value() || !end.has_value() ||
          !aligned.IsWordStart(*begin) || !aligned.IsWordEnd(*end)) {
        return absl::StrCat("V3: ", segment.surface,
                            " is not between word boundaries");
      }
    }
    reading += segment.reading;
    asr += segment.asr;
  }
  if (reading != aligned.reading) {
    return absl::StrCat("V1: reading ", reading, " != ", aligned.reading);
  }
  if (asr != text) return absl::StrCat("V2: ", asr, " != ", text);
  return "";
}

}  // namespace live
}  // namespace mozc
