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

#ifndef MOZC_ZEN_ENGINE_USE_H_
#define MOZC_ZEN_ENGINE_USE_H_

// Who uses the engines, neural conversion (zenz) and speech recognition,
// and so whether each is wanted. Each engine on its own: one's switch never
// loads, reloads, closes or delays the other.
//
// A user's switch (the settings tool's Mozc Zen tab: zenz, "Use neural
// conversion"; voice, "Use speech recognition") says whether this user's
// input method uses the engine. An engine is wanted (loaded and warmed up
// in the background; closed and its memory freed when no more) while it is
// used. Today the engines live in the user's own process (the fcitx5
// addon; on Windows the server and mozc_voice), whose one user is this
// config's: wanted iff this user's switch is on. A machine-wide service
// would want an engine while a client connected to it uses it (per engine,
// the count of its clients with that switch on); only the *EngineWanted
// functions would change. (The forms on ZenSettings: zen_settings.h.)

#include "protocol/config.pb.h"

namespace mozc {
namespace zen {

inline bool ZenzUsed(const config::Config::ZenConfig& zen) {
  return zen.zenz();
}
inline bool VoiceUsed(const config::Config::ZenConfig& zen) {
  return zen.voice();
}

inline bool ZenzEngineWanted(const config::Config::ZenConfig& zen) {
  return ZenzUsed(zen);
}
inline bool VoiceEngineWanted(const config::Config::ZenConfig& zen) {
  return VoiceUsed(zen);
}

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ENGINE_USE_H_
