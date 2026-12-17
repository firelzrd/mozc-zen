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

#include "zen/peek.h"

#include <optional>
#include <string>

#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"

namespace mozc {
namespace zen {

std::optional<Peek> PeekOf(const commands::Output& output,
                           const bool live_conversion) {
  std::string key, value;
  for (const auto& segment : output.preedit().segment()) {
    if (!live_conversion &&
        segment.annotation() == commands::Preedit::Segment::HIGHLIGHT) {
      return std::nullopt;  // converting: its own operations
    }
    key += segment.key();
    value += segment.value();
  }
  if (value.empty()) {
    return std::nullopt;
  }
  if (live_conversion) {
    // The reading, always: the peek key with Enter commits kana.
    return Peek{.text = key.empty() ? value : key,
                .commit = commands::SessionCommand::COMMIT_PEEK};
  }
  // Kana is shown: the conversion of the whole reading, if any.
  for (const auto& candidate : output.all_candidate_words().candidates()) {
    if (candidate.key() == value && candidate.value() != value) {
      return Peek{.text = candidate.value(),
                  .commit = commands::SessionCommand::SUBMIT_CANDIDATE,
                  .candidate_id = candidate.id()};
    }
  }
  return std::nullopt;
}

std::optional<Peek> ReadPeek(const commands::Output& output) {
  if (!output.has_zen_peek() || output.zen_peek().text().empty()) {
    return std::nullopt;
  }
  return Peek{.text = output.zen_peek().text(),
              .commit = output.zen_peek().commit(),
              .candidate_id = output.zen_peek().candidate_id()};
}

bool ChoosingCandidate(const commands::CandidateWindow& window) {
  return window.category() != commands::SUGGESTION;
}

}  // namespace zen
}  // namespace mozc
