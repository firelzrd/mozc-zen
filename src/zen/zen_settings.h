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

// The first existing Mozc Zen data file <name> (the models), in
// $MOZC_ZEN_DATA_DIR, then on Linux $XDG_DATA_HOME/mozc-zen/ (default
// ~/.local/share/mozc-zen/), the download directory (ZenDownloadDir:
// /var/lib/mozc-zen/), /usr/local/share/mozc-zen/ and /usr/share/mozc-zen/,
// on Windows <the server's directory>\mozc-zen\ and the download directory
// (<ProgramData>\Mozc Zen\); empty if none.
std::string FindZenDataFile(const std::string& name);

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ZEN_SETTINGS_H_
