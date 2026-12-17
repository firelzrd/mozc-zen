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

#ifndef MOZC_ZEN_PEEK_H_
#define MOZC_ZEN_PEEK_H_

// The peek (see hold_keys.h): the other form of what is being composed,
// shown while the peek key is held, and how Enter commits it then.

#include <cstdint>
#include <optional>
#include <string>

#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"

namespace mozc {
namespace zen {

struct Peek {
  std::string text;
  // The command that commits `text` (with `candidate_id` for
  // SUBMIT_CANDIDATE).
  commands::SessionCommand::CommandType commit = commands::SessionCommand::NONE;
  int32_t candidate_id = 0;
};

// With live conversion always the reading (even where the display shows kana,
// and also while a block is selected); else, while composing (not while a
// segment is focused for conversion), the conversion of the whole reading
// among the candidates, if any. The
// server puts it in the output (Output.zen_peek).
std::optional<Peek> PeekOf(const commands::Output& output,
                           bool live_conversion);

// The peek the server put in `output`, for the frontends.
std::optional<Peek> ReadPeek(const commands::Output& output);

// Whether `window` was opened with Space (the conversion's, or the
// whole-sentence predictions of live conversion), not the suggestions shown
// while typing: holding the voice key goes through its candidates then
// (HoldKeys::Context::choosing_candidate).
bool ChoosingCandidate(const commands::CandidateWindow& window);

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_PEEK_H_
