// Copyright 2010-2021, Google Inc.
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
//     * Neither the name of Google Inc. nor the names of its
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


// Voice input check: recognizes 16 kHz mono 16-bit WAV files, or records
// from the microphone (--mic_seconds) with partial results, through
// mozc::voice::VoiceInput. --mic_wav plays a WAV file as the microphone
// (with --vad_model: cut in pauses, as in the input method).
//   voice_input_main --model_dir=DIR a.wav b.wav
//   voice_input_main --model_dir=DIR --mic_seconds=4
//   voice_input_main --model_dir=DIR --vad_model=silero_vad.onnx \
//     --mic_wav=a.wav --mic_seconds=10

#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "voice/voice_input.h"

ABSL_FLAG(std::string, model_dir, "", "ReazonSpeech k2 model directory");
ABSL_FLAG(int, threads, 2, "recognizer threads");
ABSL_FLAG(int, mic_seconds, 0, "record this long from the microphone");
ABSL_FLAG(std::string, mic_wav, "", "play this WAV file as the microphone");
ABSL_FLAG(std::string, vad_model, "", "Silero VAD model");

namespace {

// The samples of a canonical PCM WAV file (16 kHz mono 16-bit assumed).
std::vector<float> ReadWav(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  const std::string data((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  std::vector<float> samples;
  const size_t pos = data.find("data");
  if (pos == std::string::npos || pos + 8 > data.size()) return samples;
  for (size_t i = pos + 8; i + 1 < data.size(); i += 2) {
    int16_t v;
    std::memcpy(&v, data.data() + i, 2);
    samples.push_back(v / 32768.0f);
  }
  return samples;
}

}  // namespace

int main(int argc, char** argv) {
  const std::vector<char*> files = absl::ParseCommandLine(argc, argv);
  mozc::voice::VoiceInput::Options options;
  options.model_dir = absl::GetFlag(FLAGS_model_dir);
  options.num_threads = absl::GetFlag(FLAGS_threads);
  options.vad_model = absl::GetFlag(FLAGS_vad_model);
  if (!absl::GetFlag(FLAGS_mic_wav).empty()) {
    options.fake_microphone = ReadWav(absl::GetFlag(FLAGS_mic_wav));
  }
  auto voice = mozc::voice::VoiceInput::Create(options);
  if (!voice) {
    std::cerr << "voice input unavailable\n";
    return 1;
  }
  auto recognize = [&](std::vector<float> samples) {
    std::promise<std::string> text;
    const auto t0 = std::chrono::steady_clock::now();
    voice->Recognize(std::move(samples),
                     [&](std::string s) { text.set_value(std::move(s)); });
    std::string s = text.get_future().get();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    return std::make_pair(s, ms);
  };
  for (size_t i = 1; i < files.size(); ++i) {
    const auto [text, ms] = recognize(ReadWav(files[i]));
    std::cout << files[i] << "\t" << ms << "ms\t" << text << "\n";
  }
  if (const int seconds = absl::GetFlag(FLAGS_mic_seconds); seconds > 0) {
    const auto start = std::chrono::steady_clock::now();
    voice->SetPartialCallback(
        [start](std::string s) {
          std::cout << "  partial at "
                    << std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count()
                    << "ms: " << s << std::endl;
        },
        400);
    // Let the model (and VAD) load first, as in the input method.
    std::promise<std::string> loaded;
    voice->Recognize({}, [&](std::string s) { loaded.set_value(s); });
    loaded.get_future().get();
    voice->Start();
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    std::promise<std::string> text;
    const auto t0 = std::chrono::steady_clock::now();
    voice->Finish([&](std::string s) { text.set_value(std::move(s)); });
    const std::string s = text.get_future().get();
    std::cout << "final ("
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - t0)
                     .count()
              << "ms after release): " << s << "\n";
  }
  return 0;
}
