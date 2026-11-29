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

#include "session/key_info_util.h"

#include <algorithm>
#include <istream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/log/log.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/config_file_stream.h"
#include "base/util.h"
#include "composer/key_event_util.h"
#include "composer/key_parser.h"
#include "config/config_handler.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/keymap.h"

namespace mozc {
namespace {

using ::mozc::config::Config;

std::vector<KeyInformation> ExtractSortedDirectModeKeysFromStream(
    std::istream* ifs) {
  constexpr absl::string_view kModeDirect = "Direct";
  constexpr absl::string_view kModeDirectInput = "DirectInput";

  std::vector<KeyInformation> result;

  std::string line;
  std::getline(*ifs, line);  // Skip the first line.
  while (!ifs->eof()) {
    std::getline(*ifs, line);
    Util::ChopReturns(&line);
    if (line.empty() || line[0] == '#') {
      // empty or comment
      continue;
    }
    std::vector<absl::string_view> rules =
        absl::StrSplit(line, '\t', absl::SkipEmpty());
    if (rules.size() != 3) {
      LOG(ERROR) << "Invalid format: " << line;
      continue;
    }
    if (!(rules[0] == kModeDirect || rules[0] == kModeDirectInput)) {
      continue;
    }
    commands::KeyEvent key_event;
    if (KeyParser::ParseKey(rules[1], &key_event)) {
      KeyInformation info;
      if (KeyEventUtil::GetKeyInformation(key_event, &info)) {
        result.push_back(info);
      }
    }
  }

  absl::c_sort(result);
  return result;
}

std::vector<KeyInformation> ExtractSortedDirectModeKeysFromFile(
    const std::string& filename) {
  std::unique_ptr<std::istream> ifs(ConfigFileStream::LegacyOpen(filename));
  if (ifs == nullptr) {
    DLOG(FATAL) << "could not open file: " << filename;
    return std::vector<KeyInformation>();
  }
  return ExtractSortedDirectModeKeysFromStream(ifs.get());
}

}  // namespace

std::vector<KeyInformation> KeyInfoUtil::ExtractSortedDirectModeKeys(
    const config::Config& config) {
  std::vector<KeyInformation> result;
  const config::Config::SessionKeymap& keymap = config.session_keymap();
  if (keymap == Config::CUSTOM && !config.custom_keymap_table().empty()) {
    std::istringstream ifs(config.custom_keymap_table());
    result = ExtractSortedDirectModeKeysFromStream(&ifs);
  } else {
    if (keymap == Config::CUSTOM) {
      LOG(WARNING) << "custom_keymap_table is empty. use default setting";
    }
    const char* keymap_file = keymap::KeyMapManager::GetKeyMapFileName(
        keymap == Config::CUSTOM ? config::ConfigHandler::GetDefaultKeyMap()
                                 : keymap);
    result = ExtractSortedDirectModeKeysFromFile(keymap_file);
  }

  // The overlays add keys as KeyMapManager(config) applies them; Mozc Zen's
  // Henkan / Muhenkan overlay is applied whatever the keymap when it is on.
  std::vector<Config::SessionKeymap> overlays;
  for (const int overlay : config.overlay_keymaps()) {
    overlays.push_back(static_cast<Config::SessionKeymap>(overlay));
  }
  if (config.zen_config().henkan_muhenkan_on_off()) {
    overlays.push_back(Config::OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF);
  }
  for (const Config::SessionKeymap overlay : overlays) {
    if (const char* file = keymap::KeyMapManager::GetKeyMapFileName(overlay);
        file != nullptr) {
      const std::vector<KeyInformation> keys =
          ExtractSortedDirectModeKeysFromFile(file);
      result.insert(result.end(), keys.begin(), keys.end());
    }
  }

  absl::c_sort(result);
  result.erase(std::unique(result.begin(), result.end()), result.end());
  return result;
}

bool KeyInfoUtil::ContainsKey(absl::Span<const KeyInformation> sorted_keys,
                              const commands::KeyEvent& key_event) {
  KeyInformation key_info;
  if (!KeyEventUtil::GetKeyInformation(key_event, &key_info)) {
    return false;
  }
  return absl::c_binary_search(sorted_keys, key_info);
}

}  // namespace mozc
