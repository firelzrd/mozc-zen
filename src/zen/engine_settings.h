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

#ifndef MOZC_ZEN_ENGINE_SETTINGS_H_
#define MOZC_ZEN_ENGINE_SETTINGS_H_

// What the engines (zenz, speech recognition) are built with: whether one
// is wanted at all (its use switch: engine_use.h), and the settings of the
// AI tab (and their environment variables), compared to tell whether a new
// config needs a new engine, or none (EngineReloader). Each engine's from
// its own settings only: a change for one never reloads the other.
// Settings read at each use (the completion threshold, the silence level,
// Space computed ahead, the keys) are not part of them, so changing those
// reloads nothing.

#include <optional>
#include <string>

#include "zen/zen_settings.h"

namespace mozc {
namespace zen {

struct ZenzEngineSettings {
  std::string model_path;
  // CPU threads; 0: one per physical core (resolved when built).
  int threads = 0;
  bool gpu = false;
  // With gpu: the device chosen (empty: automatic; zenz/gpu_device.h).
  std::string gpu_device;
  std::string gpu_device_pci;
  bool npu = false;
  std::string npu_root;  // empty: the default engines' directory
  int speculate_delay_ms = 0;
  bool operator==(const ZenzEngineSettings&) const = default;
};

// nullopt: no zenz engine (not wanted: neural conversion is not used; or
// no model).
std::optional<ZenzEngineSettings> ZenzEngineSettingsOf(
    const ZenSettings& settings);

// The zenz model, first found of: $MOZC_ZENZ_MODEL, <user profile>/zenz.gguf
// (a user's own model), zenz-<variant>.gguf among the Mozc Zen data
// (FindZenDataFile), where <variant> is the "zenz_model" setting (default
// "small"; the package also ships "xsmall", lighter for slow CPUs). Empty
// if none exists.
std::string ZenzModelPath(const ZenSettings& settings);

struct VoiceEngineSettings {
  // Directory of the ReazonSpeech k2 model.
  std::string model_dir;
  std::string vad_model;  // Silero VAD; empty: none
  int threads = 2;
  bool operator==(const VoiceEngineSettings&) const = default;
};

// nullopt: no speech recognition engine (not wanted: speech recognition
// is not used; or no model). The model: $MOZC_ZEN_VOICE_MODEL, or reazon-k2 among the Mozc
// Zen data.
std::optional<VoiceEngineSettings> VoiceEngineSettingsOf(
    const ZenSettings& settings);

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ENGINE_SETTINGS_H_
