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

// The voice process of Mozc Zen (mozc_voice): records from the microphone
// and recognizes the speech for input methods that cannot do it in their
// own process (the Windows TIP lives inside the applications: one model
// per application, and no microphone in sandboxed ones). It answers
// VoiceRequests (protocol/voice.proto) over Mozc's IPC as "voice"; one
// runs per user session.
//   mozc_voice [--fake_microphone=a.wav]  (16 kHz mono 16-bit, for tests)

#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "base/init_mozc.h"
#include "ipc/ipc.h"
#include "protocol/voice.pb.h"
#include "voice/voice_input.h"
#include "zen/zen_settings.h"

ABSL_FLAG(std::string, fake_microphone, "",
          "a 16 kHz mono 16-bit WAV file played as the microphone (tests)");

namespace mozc {
namespace voice {
namespace {

std::vector<float> ReadWav(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  const std::string data((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  std::vector<float> samples;
  // The PCM data after the 44-byte header of a plain WAV file.
  for (size_t i = 44; i + 1 < data.size(); i += 2) {
    const int16_t v = static_cast<int16_t>(
        static_cast<uint8_t>(data[i]) | (static_cast<uint8_t>(data[i + 1]) << 8));
    samples.push_back(v / 32768.0f);
  }
  return samples;
}

class VoiceServer : public IPCServer {
 public:
  explicit VoiceServer(std::unique_ptr<VoiceInput> voice)
      : IPCServer("voice", /*num_connections=*/4, absl::Seconds(2)),
        voice_(std::move(voice)) {}

  bool Process(absl::string_view request_data,
               std::string* response_data) override {
    VoiceRequest request;
    VoiceResponse response;
    if (!request.ParseFromString(request_data)) {
      response_data->clear();
      return true;
    }
    absl::MutexLock lock(mutex_);
    switch (request.type()) {
      case VoiceRequest::START:
        if (request.min_level_permille() > 0) {
          voice_->SetMinPeakRms(request.min_level_permille() / 1000.0f);
        }
        if (voice_->Start()) {
          const uint64_t recording = ++recording_;
          partial_.clear();
          text_.reset();
          voice_->SetPartialCallback(
              [this, recording](std::string partial) {
                absl::MutexLock lock(mutex_);
                if (recording == recording_) partial_ = std::move(partial);
              },
              /*interval_ms=*/400);
          response.set_recording(recording);
        } else {
          response.set_recording(0);
        }
        break;
      case VoiceRequest::FINISH:
        if (request.recording() == recording_) {
          const uint64_t recording = recording_;
          voice_->Finish([this, recording](std::string text) {
            absl::MutexLock lock(mutex_);
            if (recording == recording_) text_ = std::move(text);
          });
        }
        response.set_recording(recording_);
        break;
      case VoiceRequest::CANCEL:
        if (request.recording() == recording_) {
          voice_->Cancel();
          ++recording_;  // drops what is still on the way
        }
        response.set_recording(recording_);
        break;
      case VoiceRequest::POLL:
      default:
        response.set_recording(recording_);
        if (request.recording() == recording_) {
          response.set_partial(partial_);
          if (text_.has_value()) {
            response.set_text(*text_);
            response.set_done(true);
          }
        }
        break;
    }
    response.SerializeToString(response_data);
    return true;
  }

 private:
  std::unique_ptr<VoiceInput> voice_;
  absl::Mutex mutex_;
  uint64_t recording_ ABSL_GUARDED_BY(mutex_) = 0;
  std::string partial_ ABSL_GUARDED_BY(mutex_);
  std::optional<std::string> text_ ABSL_GUARDED_BY(mutex_);
};

// The voice settings of Mozc Zen (the settings tool's Mozc Zen tab) and
// its model files.
VoiceInput::Options ZenVoiceOptions() {
  VoiceInput::Options options;
  const zen::ZenSettings settings = zen::ReadZenSettings();
  const std::string tokens = zen::FindZenDataFile("reazon-k2/tokens.txt");
  if (!tokens.empty()) {
    options.model_dir = tokens.substr(0, tokens.find_last_of("/\\"));
  }
  options.vad_model = zen::FindZenDataFile("silero_vad.onnx");
  options.num_threads =
      static_cast<int>(zen::ZenSettingNumber(settings, "voice_threads", 2));
  options.min_peak_rms = static_cast<float>(zen::ZenSettingNumber(
      settings, "voice_min_level", options.min_peak_rms));
  if (const std::string wav = absl::GetFlag(FLAGS_fake_microphone);
      !wav.empty()) {
    options.fake_microphone = ReadWav(wav);
  }
  return options;
}

}  // namespace
}  // namespace voice
}  // namespace mozc

int main(int argc, char** argv) {
  mozc::InitMozc(argv[0], &argc, &argv);
  // No engine while the machine's switch is off (zen_settings.h).
  if (!mozc::zen::VoiceEngineOn(mozc::zen::ReadZenSettings())) {
    LOG(INFO) << "speech recognition is off on this machine";
    return 0;
  }
  std::unique_ptr<mozc::voice::VoiceInput> voice =
      mozc::voice::VoiceInput::Create(mozc::voice::ZenVoiceOptions());
  if (voice == nullptr) {
    LOG(ERROR) << "no voice input (no model or no sherpa-onnx)";
    return 1;
  }
  mozc::voice::VoiceServer server(std::move(voice));
  if (!server.Connected()) {
    LOG(ERROR) << "another voice process is running";
    return 1;
  }
  server.Loop();
  return 0;
}
