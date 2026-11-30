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

// The microphone through PulseAudio's simple API (see microphone.h).

#include <pulse/error.h>
#include <pulse/simple.h>

#include <cstddef>
#include <cstdint>
#include <memory>

#include "absl/log/log.h"
#include "voice/microphone.h"

namespace mozc {
namespace voice {
namespace {

class PulseMicrophone : public Microphone {
 public:
  explicit PulseMicrophone(pa_simple* stream) : stream_(stream) {}
  ~PulseMicrophone() override { pa_simple_free(stream_); }

  bool Read(float* samples, size_t count) override {
    int error = 0;
    if (pa_simple_read(stream_, samples, count * sizeof(float), &error) < 0) {
      LOG(WARNING) << "voice input: " << pa_strerror(error);
      return false;
    }
    return true;
  }

 private:
  pa_simple* const stream_;
};

}  // namespace

std::unique_ptr<Microphone> OpenMicrophone() {
  const pa_sample_spec spec = {PA_SAMPLE_FLOAT32LE, Microphone::kSampleRate,
                               1};
  pa_buffer_attr attr = {};
  attr.maxlength = static_cast<uint32_t>(-1);
  // Small fragments (20 ms), so that a recording stops quickly.
  attr.fragsize = Microphone::kSampleRate / 50 * sizeof(float);
  int error = 0;
  pa_simple* stream =
      pa_simple_new(nullptr, "Mozc Zen", PA_STREAM_RECORD, nullptr,
                    "voice input", &spec, nullptr, &attr, &error);
  if (stream == nullptr) {
    LOG(WARNING) << "voice input: cannot open the microphone: "
                 << pa_strerror(error);
    return nullptr;
  }
  return std::make_unique<PulseMicrophone>(stream);
}

}  // namespace voice
}  // namespace mozc
