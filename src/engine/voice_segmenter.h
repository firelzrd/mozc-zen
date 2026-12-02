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


#ifndef MOZC_ENGINE_VOICE_SEGMENTER_H_
#define MOZC_ENGINE_VOICE_SEGMENTER_H_

// Mozc's side of the voice segments (live/voice_segments.h,
// docs/design_doc/voice_segments.md): the reverse conversion and the user
// dictionary behind the pure functions' interfaces.

#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "converter/converter_interface.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "live/voice_segments.h"

namespace mozc {
namespace engine {

// The reverse conversion of `text` (ConverterInterface::
// StartReverseConversion, once), phrase by phrase: each phrase's key is its
// part of the text, its first candidate's value its reading, and the
// candidate's content key and value its content word. nullopt if it fails.
std::optional<std::vector<live::ReversePhrase>> ReversePhrases(
    const ConverterInterface& converter, absl::string_view text);

// The priority of a user dictionary word (zenz_learning.md §7.5) that is
// not a suppression word.
//
// TODO(dict-priority): the per-word priority (低/中/高) is not in the user
// dictionary yet (the branch dict-priority adds it); until it lands every
// word is 中. Hook it up here: read the word's priority and map 低 to
// kLow, 中 to kMid and 高 to kHigh.
live::WordPriority UserWordPriority(const dictionary::Token& token);

// The user dictionary's words as the voice segments look them up: a
// snapshot taken once (the words loaded at that time), the suppression
// words as kSuppressed.
class UserDictionaryWords : public live::UserWordLookup {
 public:
  explicit UserDictionaryWords(
      const dictionary::UserDictionaryInterface& dictionary);

  std::vector<live::UserWord> LookupPrefix(
      const std::string& reading) const override;

  size_t size() const { return words_.size(); }

 private:
  // By reading, each reading's words in the dictionary's order.
  std::vector<live::UserWord> words_;
};

// The blocks of a voice result `text` (live::VoiceSegments) with the
// converter's reverse conversion and its user dictionary (none: no words).
std::vector<live::VoiceSegment> SegmentVoiceResult(
    const ConverterInterface& converter, absl::string_view text);

}  // namespace engine
}  // namespace mozc

#endif  // MOZC_ENGINE_VOICE_SEGMENTER_H_
