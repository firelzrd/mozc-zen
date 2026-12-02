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


#ifndef MOZC_LIVE_VOICE_SEGMENTS_H_
#define MOZC_LIVE_VOICE_SEGMENTS_H_

// A voice result in blocks (docs/design_doc/voice_segments.md): the text
// recognized from speech (T, the ASR's surface) is read back with the
// reverse conversion, the user dictionary's words are put where they fit
// on the reading, and the rest is cut into the reverse conversion's
// phrases. What is shown stays T, word for word, except where a user
// dictionary word was put.
//
// Three pure functions with nothing of Mozc inside (the reverse conversion
// and the user dictionary come in through ReverseConversion and
// UserWordLookup):
//   ① AlignReverse    T and its reading R, piece by piece (AlignedText)
//   ② MatchUserWords  the user dictionary's words on the reading
//   ③ SegmentVoice    the blocks (VoiceSegment), surfaces from T
// The same T, reverse conversion and dictionary give the same blocks.

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace mozc {
namespace live {

// One phrase of the reverse conversion of T: its part of T and its reading,
// and the same of its content word (the rest is its function words; empty:
// not known).
struct ReversePhrase {
  std::string surface;
  std::string reading;
  std::string content_surface;
  std::string content_reading;
};

// The reverse conversion: T's phrases in order (their surfaces make up T),
// or nullopt where it fails.
using ReverseConversion =
    std::function<std::optional<std::vector<ReversePhrase>>(
        const std::string& text)>;

// A part of a phrase: its content word, its function words, or a part that
// cannot be read (its reading is its surface).
struct VoicePiece {
  enum class Role { kContent, kFunction, kOpaque };
  std::string surface;
  std::string reading;
  Role role = Role::kContent;
  bool phrase_start = false;  // the first piece of a phrase
};

// ①'s result. A boundary is a position between pieces: boundary i is before
// pieces[i] (pieces.size(): the end); cutting there cuts both the surface
// and the reading.
struct AlignedText {
  std::string surface;  // T
  std::string reading;  // R: the pieces' readings
  std::vector<VoicePiece> pieces;

  // Where a word may start (a phrase's start) and end (a content word's
  // end, before the function words that follow it).
  bool IsWordStart(size_t boundary) const;
  bool IsWordEnd(size_t boundary) const;
};

// ① Reads T back with the reverse conversion (called once), keeping where
// each phrase and each phrase's content word start in both. A part whose
// reading has anything but hiragana (with the long vowel mark, punctuation
// and full-width symbols: IsReadable) is opaque, read as written, and so is
// a part with Latin letters, digits or emoji. A phrase whose content word is not known is
// one piece that ends no word (§7). If the reverse conversion fails, T is
// one opaque piece.
AlignedText AlignReverse(const std::string& text,
                         const ReverseConversion& reverse);

// A character a reading may have: hiragana, the long vowel mark, the
// Japanese punctuation and full-width symbols.
bool IsReadable(char32_t c);

// The priority of a user dictionary word (zenz_learning.md §7.5), the
// suppression words as the lowest.
enum class WordPriority { kSuppressed, kLow, kMid, kHigh };

struct UserWord {
  std::string reading;
  std::string surface;
  WordPriority priority = WordPriority::kMid;
  bool suggestion_only = false;
};

// The user dictionary as ② sees it.
class UserWordLookup {
 public:
  virtual ~UserWordLookup() = default;
  // The words whose reading is a prefix of `reading`, in the dictionary's
  // order.
  virtual std::vector<UserWord> LookupPrefix(
      const std::string& reading) const = 0;
};

// A word put on the pieces between the boundaries `begin` and `end`.
struct WordMatch {
  size_t begin = 0;
  size_t end = 0;
  UserWord word;
};

// ② The user dictionary's words on the reading, from the left, the longest
// at each word start. A word applies when its priority is 中 or 高 (not 低,
// not a suppression word, not suggestion-only), its reading ends at a word
// end (it may run over phrase boundaries: a compound) and it covers no
// opaque piece. Among the words that apply at one start: the longest
// reading, then 高, then the one written as T writes the span, then the
// first in the dictionary's order. The search goes on after a word put.
std::vector<WordMatch> MatchUserWords(const AlignedText& text,
                                      const UserWordLookup& words);

// A block of a voice result.
struct VoiceSegment {
  enum class Kind {
    kAsr,     // as recognized
    kWord,    // a user dictionary word put on the reading
    kOpaque,  // not read (its reading is its surface)
  };
  std::string reading;
  std::string surface;  // what is shown
  std::string asr;      // T's text of the block (the surface but in kWord)
  Kind kind = Kind::kAsr;
  WordPriority word_priority = WordPriority::kMid;  // kWord: 中 or 高

  bool operator==(const VoiceSegment&) const = default;
};

// ③ The blocks: each word put is one; the rest is cut into the reverse
// conversion's phrases (a phrase's content and function words together);
// the function words a word leaves of its last phrase are one, and each
// opaque piece is one on its own.
std::vector<VoiceSegment> SegmentVoice(const AlignedText& text,
                                       const std::vector<WordMatch>& matches);

// ①, ② and ③.
std::vector<VoiceSegment> VoiceSegments(const std::string& text,
                                        const ReverseConversion& reverse,
                                        const UserWordLookup& words);

// The rules V1-V3 of the design (§4) for the blocks of `text`, made from
// `aligned` with `words`: empty if they hold, else what is wrong. V1: the
// readings make up `aligned`'s reading; V2: the ASR's texts make up `text`,
// shown as they are but in words; V3: a word is in `words` with priority 中
// or 高, between a word start and a word end.
std::string CheckVoiceSegments(const std::string& text,
                               const AlignedText& aligned,
                               const std::vector<VoiceSegment>& segments,
                               const UserWordLookup& words);

}  // namespace live
}  // namespace mozc

#endif  // MOZC_LIVE_VOICE_SEGMENTS_H_
