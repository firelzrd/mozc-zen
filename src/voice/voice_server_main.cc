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
// runs per user session. It follows the settings as they are saved
// (config1.db, looked at twice a second): a change of what the engine is
// built with builds a new one in the background, used once it is loaded
// and nothing is being recorded or recognized; speech recognition no more
// wanted (the user's switch, voice, turned off: zen/engine_use.h) ends the
// process, which frees the engine (the TIP starts it again when it is
// turned on).
//   mozc_voice [--fake_microphone=a.wav]  (16 kHz mono 16-bit, for tests)

#include <chrono>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/log/log.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "base/file_util.h"
#include "base/init_mozc.h"
#include "base/system_util.h"
#include "config/config_handler.h"
#include "ipc/ipc.h"
#include "protocol/voice.pb.h"
#include "voice/voice_input.h"
#include "zen/engine_reloader.h"
#include "zen/engine_settings.h"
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

// Threads: Process() runs on the IPC server's thread, Install() on the
// reloader's and SwapWhenIdle() on the main thread, all under mutex_.
class VoiceServer : public IPCServer {
 public:
  using Reloader = zen::EngineReloader<zen::VoiceEngineSettings, VoiceInput>;

  VoiceServer() : IPCServer("voice", /*num_connections=*/4, absl::Seconds(2)) {}

  // A new engine (nullptr: none), put in use by SwapWhenIdle().
  void Install(std::shared_ptr<VoiceInput> voice) {
    absl::MutexLock lock(mutex_);
    pending_ = std::move(voice);
  }

  // Puts the new engine in use unless the one in use is recording or
  // recognizing; returns the old one, to be retired.
  std::shared_ptr<VoiceInput> SwapWhenIdle() {
    absl::MutexLock lock(mutex_);
    if (!pending_.has_value() || (voice_ != nullptr && !voice_->idle())) {
      return nullptr;
    }
    std::shared_ptr<VoiceInput> old = std::move(voice_);
    voice_ = std::move(*pending_);
    pending_.reset();
    LOG(INFO) << "speech recognition: new engine in use";
    return old;
  }

  bool Process(absl::string_view request_data,
               std::string* response_data) override {
    VoiceRequest request;
    VoiceResponse response;
    if (!request.ParseFromString(request_data)) {
      response_data->clear();
      return true;
    }
    absl::MutexLock lock(mutex_);
    if (voice_ == nullptr) {
      // Not loaded yet: no recording (the input method tries again later).
      response.set_recording(0);
      response.SerializeToString(response_data);
      return true;
    }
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
  absl::Mutex mutex_;
  std::shared_ptr<VoiceInput> voice_ ABSL_GUARDED_BY(mutex_);
  std::optional<std::shared_ptr<VoiceInput>> pending_ ABSL_GUARDED_BY(mutex_);
  uint64_t recording_ ABSL_GUARDED_BY(mutex_) = 0;
  std::string partial_ ABSL_GUARDED_BY(mutex_);
  std::optional<std::string> text_ ABSL_GUARDED_BY(mutex_);
};

// Speech recognition built for its settings with the model loaded (on the
// reloader's thread).
std::unique_ptr<VoiceInput> BuildVoice(const zen::VoiceEngineSettings& engine) {
  VoiceInput::Options options;
  options.model_dir = engine.model_dir;
  options.vad_model = engine.vad_model;
  options.num_threads = engine.threads;
  // (the user's silence level also comes with each START)
  options.min_peak_rms = static_cast<float>(zen::ZenSettingNumber(
      zen::ReadZenSettings(), "voice_min_level", options.min_peak_rms));
  if (const std::string wav = absl::GetFlag(FLAGS_fake_microphone);
      !wav.empty()) {
    options.fake_microphone = ReadWav(wav);
  }
  std::unique_ptr<VoiceInput> voice = VoiceInput::Create(options);
  if (voice == nullptr) {
    LOG(ERROR) << "no voice input (no model or no sherpa-onnx)";
    return nullptr;
  }
  voice->WaitUntilLoaded();
  return voice;
}

// The config's last write time (0: none).
FileTimeStamp ConfigTime() {
  const absl::StatusOr<FileTimeStamp> time =
      FileUtil::GetModificationTime(FileUtil::JoinPath(
          SystemUtil::GetUserProfileDirectory(), "config1.db"));
  return time.ok() ? *time : 0;
}

}  // namespace
}  // namespace voice
}  // namespace mozc

int main(int argc, char** argv) {
  mozc::InitMozc(argv[0], &argc, &argv);
  using mozc::voice::VoiceServer;
  // No engine while it is not wanted (zen/engine_use.h).
  std::optional<mozc::zen::VoiceEngineSettings> settings =
      mozc::zen::VoiceEngineSettingsOf(mozc::zen::ReadZenSettings());
  if (!settings.has_value()) {
    LOG(INFO) << "speech recognition is not used (or no model)";
    return 0;
  }
  VoiceServer server;
  if (!server.Connected()) {
    LOG(ERROR) << "another voice process is running";
    return 1;
  }
  // The engine is built in the background (until it is loaded requests get
  // no recording), and again when its settings change.
  VoiceServer::Reloader reloader(
      mozc::voice::BuildVoice,
      [&server](std::shared_ptr<mozc::voice::VoiceInput> voice) {
        server.Install(std::move(voice));
      });
  reloader.Want(settings);
  server.LoopAndReturn();
  mozc::FileTimeStamp config_time = mozc::voice::ConfigTime();
  while (true) {
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    reloader.Retire(server.SwapWhenIdle());
    if (const mozc::FileTimeStamp time = mozc::voice::ConfigTime();
        time != config_time) {
      config_time = time;
      mozc::config::ConfigHandler::Reload();
      settings =
          mozc::zen::VoiceEngineSettingsOf(mozc::zen::ReadZenSettings());
      if (!settings.has_value()) {
        LOG(INFO) << "speech recognition turned off: exiting";
        break;
      }
      reloader.Want(settings);
    }
  }
  server.Terminate();
  return 0;
}
