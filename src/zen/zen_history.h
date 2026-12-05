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


#ifndef MOZC_ZEN_ZEN_HISTORY_H_
#define MOZC_ZEN_ZEN_HISTORY_H_

#include <functional>
#include <string>

namespace mozc {
namespace zen {

// Clearing the learning (the conversion and prediction history) from the
// settings tool when the engine runs inside the input method (fcitx5), not in
// a server that the tool could ask over IPC.
//
// The tool only leaves a request in the profile; the engine, which alone
// writes the history files, applies it the next time it looks (when an input
// field gets the focus, so also right after it starts). The tool never
// removes the history files itself: a running engine keeps the history in
// memory and would save it back, and whether one is running (in this or
// another session of the user) cannot be told reliably.

// The settings tool: asks the engine of the profile `profile_dir` to clear
// the learning. False if the request could not be written.
bool RequestClearHistory(const std::string& profile_dir);

// Whether a request is waiting in `profile_dir`.
bool ClearHistoryRequested(const std::string& profile_dir);

// The same for Mozc's own history only (the user history, segment history
// and boundary history): zenz's learning (zen_learning.db, the corrections
// of the user) is kept. Used by the update that clears what 1.3.1 and older
// learned wrongly (zen_migration.cc). A separate request, applied by
// ApplyClearMozcHistoryRequest.
bool RequestClearMozcHistory(const std::string& profile_dir);
bool ClearMozcHistoryRequested(const std::string& profile_dir);

// The engine: if a request is waiting in `profile_dir`, takes it, calls
// `clear` and, when that returns true, drops the request; returns whether
// the history was cleared. A request made while `clear` runs is kept for the
// next call; one whose `clear` failed (or was cut short, e.g. by a crash) is
// tried again on the next call.
bool ApplyClearHistoryRequest(const std::string& profile_dir,
                              const std::function<bool()>& clear);

bool ApplyClearMozcHistoryRequest(const std::string& profile_dir,
                                  const std::function<bool()>& clear);

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ZEN_HISTORY_H_
