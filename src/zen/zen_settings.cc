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


#include "zen/zen_settings.h"

#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "base/file_util.h"
#include "base/system_util.h"
#include "config/config_handler.h"
#include "protocol/config.pb.h"

namespace mozc {
namespace zen {

namespace {

// The Mozc Zen tab of the settings tool (Config.zen_config), as settings
// names and values.
void ReadZenConfig(ZenSettings& settings) {
  const config::Config::ZenConfig zen =
      config::ConfigHandler::GetSharedConfig()->zen_config();
  auto flag = [](bool on) { return std::string(on ? "1" : "0"); };
  settings["live_conversion"] = flag(zen.live_conversion());
  settings["zenz_available"] = flag(zen.zenz_available());
  settings["zenz"] = flag(zen.zenz());
  settings["zenz_model"] =
      zen.zenz_model() == config::Config::ZenConfig::XSMALL ? "xsmall"
                                                                  : "small";
  if (zen.zenz_threads() > 0) {
    settings["zenz_threads"] = std::to_string(zen.zenz_threads());
  }
  settings["zenz_gpu"] = flag(zen.gpu());
  settings["zenz_gpu_device"] = zen.gpu_device();
  settings["zenz_gpu_device_pci"] = zen.gpu_device_pci();
  settings["zenz_npu"] = flag(zen.npu());
  settings["zenz_npu_speculate"] = flag(zen.npu_speculate_space());
  settings["zenz_npu_speculation_delay_ms"] =
      std::to_string(zen.npu_speculation_delay_ms());
  settings["completion"] = flag(zen.completion());
  settings["completion_threshold"] =
      std::to_string(zen.completion_threshold_percent() / 100.0);
  settings["voice_available"] = flag(zen.voice_available());
  settings["voice"] = flag(zen.voice());
  settings["voice_hold_ms"] = std::to_string(zen.hold_ms());
  settings["voice_threads"] = std::to_string(zen.voice_threads());
  settings["voice_min_level"] =
      std::to_string(zen.voice_min_level_permille() / 1000.0);
}

}  // namespace

bool ZenzEngineOn(const config::Config::ZenConfig& zen) {
  return zen.zenz_available();
}
bool ZenzUsed(const config::Config::ZenConfig& zen) {
  return ZenzEngineOn(zen) && zen.zenz();
}
bool VoiceEngineOn(const config::Config::ZenConfig& zen) {
  return zen.voice_available();
}
bool VoiceUsed(const config::Config::ZenConfig& zen) {
  return VoiceEngineOn(zen) && zen.voice();
}

double CompletionThreshold(const config::Config::ZenConfig& zen) {
  return zen.completion_threshold_percent() / 100.0;
}

bool ZenzEngineOn(const ZenSettings& settings) {
  return ZenSettingIsOn(settings, "zenz_available", true);
}
bool ZenzUsed(const ZenSettings& settings) {
  return ZenzEngineOn(settings) && ZenSettingIsOn(settings, "zenz", true);
}
bool VoiceEngineOn(const ZenSettings& settings) {
  return ZenSettingIsOn(settings, "voice_available", true);
}
bool VoiceUsed(const ZenSettings& settings) {
  return VoiceEngineOn(settings) && ZenSettingIsOn(settings, "voice", true);
}

ZenSettings ReadZenSettings() {
  ZenSettings settings;
  std::ifstream in(FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "request_flags"));
  std::string line;
  while (std::getline(in, line)) {
    const size_t eq = line.find('=');
    if (line.empty() || line[0] == '#' || eq == std::string::npos) {
      continue;
    }
    settings[line.substr(0, eq)] = line.substr(eq + 1);
  }
  // The settings tool decides what it shows.
  ReadZenConfig(settings);
  return settings;
}

bool ZenSettingIsOn(const ZenSettings& settings, const std::string& name,
                     bool default_value) {
  const auto it = settings.find(name);
  if (it == settings.end()) return default_value;
  return it->second == "1" || it->second == "true";
}

double ZenSettingNumber(const ZenSettings& settings, const std::string& name,
                         double default_value) {
  const auto it = settings.find(name);
  if (it == settings.end()) return default_value;
  char* end = nullptr;
  const double value = std::strtod(it->second.c_str(), &end);
  return end == it->second.c_str() ? default_value : value;
}

std::string FindZenDataFile(const std::string& name) {
  std::vector<std::string> dirs;
  if (const char* own = std::getenv("MOZC_ZEN_DATA_DIR"); own && *own) {
    dirs.push_back(own);
  }
#ifdef _WIN32
  dirs.push_back(
      FileUtil::JoinPath(SystemUtil::GetServerDirectory(), "mozc-zen"));
#else   // _WIN32
  std::vector<std::string> roots;
  if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
    roots.push_back(xdg);
  } else if (const char* home = std::getenv("HOME"); home && *home) {
    roots.push_back(FileUtil::JoinPath(home, ".local/share"));
  }
  roots.push_back("/usr/local/share");
  roots.push_back("/usr/share");
  for (const std::string& root : roots) {
    dirs.push_back(FileUtil::JoinPath(root, "mozc-zen"));
  }
#endif  // _WIN32
  for (const std::string& dir : dirs) {
    const std::string path = FileUtil::JoinPath(dir, name);
    if (FileUtil::FileExists(path).ok()) return path;
  }
  return "";
}

}  // namespace zen
}  // namespace mozc
