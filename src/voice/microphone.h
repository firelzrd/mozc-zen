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

#ifndef MOZC_VOICE_MICROPHONE_H_
#define MOZC_VOICE_MICROPHONE_H_

// The default microphone, read as 16 kHz mono float samples: PulseAudio
// (or PipeWire's PulseAudio service) on Linux, WASAPI on Windows. Used by
// one thread at a time (voice_input.cc's recording thread), which opens it
// too.

#include <cstddef>
#include <memory>

namespace mozc {
namespace voice {

class Microphone {
 public:
  static constexpr int kSampleRate = 16000;

  virtual ~Microphone() = default;
  // Waits for `count` samples and puts them in `samples`; false on an error
  // (the recording ends).
  virtual bool Read(float* samples, size_t count) = 0;
};

// nullptr if there is no microphone to open (the reason is logged).
std::unique_ptr<Microphone> OpenMicrophone();

}  // namespace voice
}  // namespace mozc

#endif  // MOZC_VOICE_MICROPHONE_H_
