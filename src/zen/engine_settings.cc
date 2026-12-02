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

#include "zen/engine_settings.h"

#include <cstdlib>
#include <optional>
#include <string>

#include "base/file_util.h"
#include "base/system_util.h"
#include "zen/zen_settings.h"

namespace mozc {
namespace zen {

std::string ZenzModelPath(const ZenSettings& settings) {
  const char* env = std::getenv("MOZC_ZENZ_MODEL");
  if (env && *env) return env;
  const std::string own = FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "zenz.gguf");
  if (FileUtil::FileExists(own).ok()) return own;
  const auto it = settings.find("zenz_model");
  return FindZenDataFile(std::string("zenz-") +
                         (it == settings.end() ? "small" : it->second) +
                         ".gguf");
}

std::optional<ZenzEngineSettings> ZenzEngineSettingsOf(
    const ZenSettings& settings) {
  // The engine follows only the machine's switch (zen_settings.h).
  if (!ZenzEngineOn(settings)) return std::nullopt;
  ZenzEngineSettings engine;
  engine.model_path = ZenzModelPath(settings);
  if (engine.model_path.empty()) return std::nullopt;
  // Threads: the "zenz_threads" setting or $MOZC_ZENZ_THREADS, else one
  // per physical core (more threads than cores share their arithmetic
  // units and make decoding slower and erratic).
  if (const int n = static_cast<int>(ZenSettingNumber(settings,
                                                      "zenz_threads", 0));
      n > 0) {
    engine.threads = n;
  } else if (const char* t = std::getenv("MOZC_ZENZ_THREADS");
             t && std::atoi(t) > 0) {
    engine.threads = std::atoi(t);
  }
  // GPU: $MOZC_ZENZ_GPU (1 or 0) when set, else the "zenz_gpu" setting
  // (default off).
  if (const char* g = std::getenv("MOZC_ZENZ_GPU"); g && *g) {
    engine.gpu = std::string(g) == "1";
  } else {
    engine.gpu = ZenSettingIsOn(settings, "zenz_gpu", false);
  }
  // The device matters only on the GPU.
  if (engine.gpu) {
    if (const auto it = settings.find("zenz_gpu_device");
        it != settings.end()) {
      engine.gpu_device = it->second;
    }
    if (const auto it = settings.find("zenz_gpu_device_pci");
        it != settings.end()) {
      engine.gpu_device_pci = it->second;
    }
  }
  // NPU: $MOZC_ZENZ_NPU=0 turns it off, another value names the engines'
  // directory (and turns it on), else the "zenz_npu" setting (default on)
  // with the default directory.
  if (const char* n = std::getenv("MOZC_ZENZ_NPU"); n && *n) {
    engine.npu = std::string(n) != "0";
    if (engine.npu) engine.npu_root = n;
  } else {
    engine.npu = ZenSettingIsOn(settings, "zenz_npu", true);
  }
  engine.speculate_delay_ms = static_cast<int>(
      ZenSettingNumber(settings, "zenz_npu_speculation_delay_ms", 0));
  return engine;
}

std::optional<VoiceEngineSettings> VoiceEngineSettingsOf(
    const ZenSettings& settings) {
  if (!VoiceEngineOn(settings)) return std::nullopt;
  VoiceEngineSettings engine;
  if (const char* env = std::getenv("MOZC_ZEN_VOICE_MODEL"); env && *env) {
    engine.model_dir = env;
  } else if (const std::string tokens =
                 FindZenDataFile("reazon-k2/tokens.txt");
             !tokens.empty()) {
    engine.model_dir = tokens.substr(0, tokens.find_last_of("/\\"));
  }
  if (engine.model_dir.empty()) return std::nullopt;
  engine.vad_model = FindZenDataFile("silero_vad.onnx");
  engine.threads =
      static_cast<int>(ZenSettingNumber(settings, "voice_threads", 2));
  return engine;
}

}  // namespace zen
}  // namespace mozc
