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

#ifndef MOZC_ZEN_ZEN_ENGINE_H_
#define MOZC_ZEN_ZEN_ENGINE_H_

// The engine of Mozc Zen: Mozc's with the zenz neural model (when its model
// is found and enabled) and Mozc Zen's words, and the request that turns on
// Mozc Zen's behaviour. Shared by the fcitx5 addon (in process) and the
// server (Windows).

#include <memory>

#include "protocol/commands.pb.h"
#include "session/session_handler.h"
#include "zen/zen_settings.h"

namespace mozc {
namespace dictionary {
class UserDictionaryInterface;
}  // namespace dictionary

namespace zen {

class ZenzSwitcher;

// Mozc Zen's settings applied to a request (live conversion, zenz, the
// smartphone-like suggestion flags; see ReadZenSettings()).
void ApplyZenRequest(commands::Request& request);
void ApplyZenRequest(const ZenSettings& settings, commands::Request& request);

// A session handler with the engine of Mozc Zen whose sessions start with
// ApplyZenRequest() applied (a client may still send its own request).
// The engine follows the settings: whenever the request filter runs (a new
// config: on the server SET_CONFIG from the settings dialog, in fcitx5 the
// config file read again), zenz is rebuilt in the background if what it is
// built with changed (engine_settings.h), and on Windows the voice process
// is started when the machine's switch is turned on.
// `serve_completions`: for the server's clients, completions are added to
// the outputs (zen_completions.h); a frontend running the engine itself asks
// zenz on its own.
std::unique_ptr<SessionHandler> CreateZenSessionHandler(
    bool serve_completions = false);

// Applies the settings tool's request to clear the learning (zen_history.h)
// to `handler`'s engine, if there is one in the user profile: clears the
// conversion history (CLEAR_USER_HISTORY) and the prediction history
// (CLEAR_USER_PREDICTION), which are saved at once. For a frontend running
// the engine itself, before it uses the engine (at the focus); a server is
// asked over IPC instead. Returns whether the history was cleared.
bool ClearHistoryIfRequested(SessionHandler& handler);

// The zenz model (switched as the settings change; unavailable while there
// is none) and the user dictionary of the engine created last (owned by
// it); null before.
ZenzSwitcher* Zenz();
dictionary::UserDictionaryInterface* UserDictionary();

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ZEN_ENGINE_H_
