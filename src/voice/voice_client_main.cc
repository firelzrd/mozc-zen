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

// Records through the voice process (mozc_voice) as an input method does:
//   voice_client_main --seconds=4
// starts recording, prints the partial results, finishes after the given
// time and prints the text. With mozc_voice --fake_microphone=a.wav it
// checks the whole path without speaking.

#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <thread>

#include "absl/flags/flag.h"
#include "base/init_mozc.h"
#include "voice/voice_client.h"

ABSL_FLAG(double, seconds, 4, "how long to record");

int main(int argc, char** argv) {
  mozc::InitMozc(argv[0], &argc, &argv);
  mozc::voice::VoiceClient client;
  uint64_t recording = 0;
  for (int i = 0; i < 50 && recording == 0; ++i) {
    // The voice process may be starting (and loading its model).
    recording = client.Start();
    if (recording == 0) std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  if (recording == 0) {
    std::cout << "no voice process\n";
    return 1;
  }
  const auto t0 = std::chrono::steady_clock::now();
  const auto end = t0 + std::chrono::milliseconds(
                            static_cast<int>(absl::GetFlag(FLAGS_seconds) * 1000));
  std::string last;
  while (std::chrono::steady_clock::now() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (std::optional<mozc::voice::VoiceClient::State> state =
            client.Poll(recording);
        state.has_value() && state->partial != last) {
      last = state->partial;
      std::cout << "partial: " << last << "\n";
    }
  }
  client.Finish(recording);
  const auto released = std::chrono::steady_clock::now();
  for (int i = 0; i < 100; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::optional<mozc::voice::VoiceClient::State> state = client.Poll(recording);
    if (state.has_value() && state->done) {
      std::cout << "text (" << std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - released)
                                   .count()
                << " ms after release): " << state->text << "\n";
      return 0;
    }
  }
  std::cout << "no text\n";
  return 1;
}
