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


#ifndef MOZC_ZEN_ZEN_SETTINGS_H_
#define MOZC_ZEN_ZEN_SETTINGS_H_

#include <map>
#include <string>

#include "protocol/config.pb.h"

namespace mozc {
namespace zen {

// Settings of Mozc Zen: the Mozc Zen tab of the settings tool (the config's
// zen_config) over <user profile>/request_flags, which keeps the
// experimental flags (one "name=value" per line, '#' starts a comment).
using ZenSettings = std::map<std::string, std::string>;
ZenSettings ReadZenSettings();

// "1" or "true" is on; anything else off.
bool ZenSettingIsOn(const ZenSettings& settings, const std::string& name,
                     bool default_value);
// A number; `default_value` when missing or not a number.
double ZenSettingNumber(const ZenSettings& settings, const std::string& name,
                         double default_value);

// The engines, neural conversion (zenz) and speech recognition, and who
// uses them. An engine's lifetime follows only the machine's switch (the
// settings tool's AI tab: zenz_available, voice_available): while it is on
// the engine is loaded and warmed up, whatever any user's settings are; off,
// there is none. A user's switch (the Mozc Zen tab: zenz, voice) only says
// whether this user's input method sends requests to the running engine,
// and takes effect without reloading it. (So a machine-wide service maps
// 1:1: its engines from the machine's switches, the requests of each
// session from its user's.) The ZenSettings forms also see request_flags.
bool ZenzEngineOn(const config::Config::ZenConfig& zen);
bool ZenzUsed(const config::Config::ZenConfig& zen);
bool VoiceEngineOn(const config::Config::ZenConfig& zen);
bool VoiceUsed(const config::Config::ZenConfig& zen);
bool ZenzEngineOn(const ZenSettings& settings);
bool ZenzUsed(const ZenSettings& settings);
bool VoiceEngineOn(const ZenSettings& settings);
bool VoiceUsed(const ZenSettings& settings);

// The user's completion threshold (completion_threshold_percent): a
// completion is offered when its probability is at least this.
double CompletionThreshold(const config::Config::ZenConfig& zen);

// The first existing Mozc Zen data file <name> (the models), in
// $MOZC_ZEN_DATA_DIR, then on Linux <data dir>/mozc-zen/ for $XDG_DATA_HOME
// (default ~/.local/share), /usr/local/share and /usr/share, on Windows
// <the server's directory>\mozc-zen\; empty if none.
std::string FindZenDataFile(const std::string& name);

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ZEN_SETTINGS_H_
