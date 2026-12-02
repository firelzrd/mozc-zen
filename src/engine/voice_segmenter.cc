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


#include "engine/voice_segmenter.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "base/strings/unicode.h"
#include "converter/candidate.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "live/voice_segments.h"

namespace mozc {
namespace engine {

std::optional<std::vector<live::ReversePhrase>> ReversePhrases(
    const ConverterInterface& converter, const absl::string_view text) {
  Segments segments;
  if (!converter.StartReverseConversion(&segments, text) ||
      segments.segments_size() == 0) {
    return std::nullopt;
  }
  std::vector<live::ReversePhrase> phrases;
  for (const Segment& segment : segments) {
    if (segment.candidates_size() == 0) return std::nullopt;
    const converter::Candidate& candidate = segment.candidate(0);
    phrases.push_back({std::string(segment.key()), candidate.value,
                       candidate.content_key, candidate.content_value});
  }
  return phrases;
}

live::WordPriority UserWordPriority(const dictionary::Token& token) {
  if (token.attributes & dictionary::Token::USER_PRIORITY_LOW) {
    return live::WordPriority::kLow;
  }
  if (token.attributes & dictionary::Token::USER_PRIORITY_HIGH) {
    return live::WordPriority::kHigh;
  }
  return live::WordPriority::kMid;
}

UserDictionaryWords::UserDictionaryWords(
    const dictionary::UserDictionaryInterface& dictionary) {
  // One snapshot of the words (GetWords() leaves out the suggestion-only
  // ones, as the lookups do).
  for (const dictionary::Token& token : dictionary.GetWords()) {
    live::UserWord word;
    word.reading = token.key;
    word.surface = token.value;
    word.priority = dictionary.IsSuppressedEntry(token.key, token.value)
                        ? live::WordPriority::kSuppressed
                        : UserWordPriority(token);
    words_.push_back(std::move(word));
  }
  std::stable_sort(words_.begin(), words_.end(),
                   [](const live::UserWord& a, const live::UserWord& b) {
                     return a.reading < b.reading;
                   });
}

namespace {

struct ByReading {
  bool operator()(const live::UserWord& a, absl::string_view b) const {
    return a.reading < b;
  }
  bool operator()(absl::string_view a, const live::UserWord& b) const {
    return a < b.reading;
  }
};

}  // namespace

std::vector<live::UserWord> UserDictionaryWords::LookupPrefix(
    const std::string& reading) const {
  // Each prefix of the reading, shortest first.
  std::vector<live::UserWord> found;
  size_t bytes = 0;
  for (const absl::string_view c : Utf8AsChars(reading)) {
    bytes += c.size();
    const absl::string_view prefix(reading.data(), bytes);
    const auto [begin, end] =
        std::equal_range(words_.begin(), words_.end(), prefix, ByReading());
    found.insert(found.end(), begin, end);
  }
  return found;
}

std::vector<live::VoiceSegment> SegmentVoiceResult(
    const ConverterInterface& converter, const absl::string_view text) {
  const live::ReverseConversion reverse = [&converter](const std::string& t) {
    return ReversePhrases(converter, t);
  };
  const dictionary::UserDictionaryInterface* dictionary =
      converter.GetUserDictionary();
  if (dictionary == nullptr) {
    class NoWords : public live::UserWordLookup {
     public:
      std::vector<live::UserWord> LookupPrefix(
          const std::string&) const override {
        return {};
      }
    };
    return live::VoiceSegments(std::string(text), reverse, NoWords());
  }
  return live::VoiceSegments(std::string(text), reverse,
                             UserDictionaryWords(*dictionary));
}

}  // namespace engine
}  // namespace mozc
