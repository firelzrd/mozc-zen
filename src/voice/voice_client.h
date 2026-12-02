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

#ifndef MOZC_VOICE_VOICE_CLIENT_H_
#define MOZC_VOICE_VOICE_CLIENT_H_

// The input method's side of the voice process (voice_server_main.cc):
// short IPC calls, so that the caller (an application's UI thread) is not
// held up. On Windows the voice process is started when it is not there
// (the call fails then; a later one finds it).

#include <cstdint>
#include <optional>
#include <string>

#include "protocol/voice.pb.h"

namespace mozc {
namespace voice {

class VoiceClient {
 public:
  // Makes sure the voice process runs (starts it if not), so that the
  // first recording does not wait for it.
  void Prepare();
  // Starts recording: the recording's number, or 0 (no voice process yet,
  // or no microphone). `min_level_permille` > 0: the user's silence level.
  uint64_t Start(int min_level_permille = 0);
  // Stops recording and has it recognized (Poll() gives the text).
  void Finish(uint64_t recording);
  // Stops recording and drops it.
  void Cancel(uint64_t recording);

  struct State {
    std::string partial;  // recognized so far while recording
    bool done = false;    // recognized after Finish(): `text`
    std::string text;
  };
  // nullopt if the voice process does not answer, or about another
  // recording (this one is gone).
  std::optional<State> Poll(uint64_t recording);

 private:
  bool Call(const VoiceRequest& request, VoiceResponse* response);
};

}  // namespace voice
}  // namespace mozc

#endif  // MOZC_VOICE_VOICE_CLIENT_H_
