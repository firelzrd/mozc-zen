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

#ifndef MOZC_WIN32_TIP_TIP_THREAD_CONTEXT_H_
#define MOZC_WIN32_TIP_TIP_THREAD_CONTEXT_H_

#include <windows.h>

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "protocol/commands.pb.h"
#include "win32/tip/tip_input_mode_manager.h"
#include "zen/hold_keys.h"

namespace mozc {
namespace win32 {
namespace tsf {

class TipThreadContext {
 public:
  TipThreadContext();

  TipInputModeManager* GetInputModeManager() { return &input_mode_manager_; }

  int32_t GetFocusRevision() const { return focus_revision_; }
  void IncrementFocusRevision();

  void set_use_async_lock_in_key_handler(bool value) {
    use_async_lock_in_key_handler_ = value;
  }
  bool use_async_lock_in_key_handler() const {
    return use_async_lock_in_key_handler_;
  }

  // Mozc Zen's keys that act when held (see tip_zen_keys.h): their state,
  // the recording of the voice process and what it has recognized so far.
  struct Zen {
    zen::HoldKeys hold_keys;
    // The voice input: the recording of the voice process and what it has
    // recognized so far.
    uint64_t recording = 0;
    std::string partial;
    int failed_polls = 0;
    // The keys pressed while the recording was being recognized: they wait
    // for the recognized text, then go as typed (T1, zen/hold_keys.h). The
    // presses, as they came, with the keyboard state of then (for the
    // modifiers); their releases are swallowed. Dropped with the recording.
    struct KeptKey {
      WPARAM wparam;
      LPARAM lparam;
      std::array<BYTE, 256> key_state;
    };
    std::vector<KeptKey> keys_while_recognizing;
    // The voice process could not record for this press of the voice key:
    // the rest of it (repeats, the release) is swallowed.
    bool swallow_voice_key = false;
    // A press of the voice key that the voice input took is still down: its
    // repeats and release are swallowed even after the voice input ended.
    bool voice_key_down = false;
    // The swallowed press was released (at release_time): a press at the
    // same moment is its repeat, still swallowed.
    bool swallow_released = false;
    uint64_t prepared_ms = 0;  // the voice process checked for
    // A release of a held key (voice or completion), waiting a moment:
    // remote control tools repeat a held key as a release and a press.
    bool release_pending = false;
    zen::HoldKeys::Key pending_key = zen::HoldKeys::Key::kOther;
    LONG release_time = 0;  // its message time (GetMessageTime())
    // The completion key accepted a completion: the press is used up until
    // no completion key comes for the hold time after a release (remote
    // control tools send its repeats as releases and presses, not always at
    // the same moment).
    bool completion_accepted = false;
    bool swallow_completion_key = false;
    // The presses of the voice and the completion keys held back (sent as
    // they were when they turn out to be taps).
    WPARAM voice_wparam = 0;
    LPARAM voice_lparam = 0;
    WPARAM completion_wparam = 0;
    LPARAM completion_lparam = 0;
    // From the last output before the key: the completion shown, the
    // composition's other form and the kind of candidate window.
    std::string completion_reading;
    std::string completion_value;
    bool has_peek = false;
    std::string peek_text;
    commands::SessionCommand::CommandType peek_commit =
        commands::SessionCommand::NONE;
    int32_t peek_candidate_id = 0;
    // The candidate window shown was opened with Space (conversion or the
    // whole-sentence predictions; not the suggestions shown while typing):
    // the voice key goes through the candidates.
    bool choosing_candidate = false;
    // What the server was asked to show.
    bool voice_shown = false;
    bool peek_shown = false;
    // The settings, read now and then from the server.
    bool voice_engine = false;   // wanted: the voice process runs
    bool voice_enabled = false;  // this user's: the voice key records
    int voice_min_level_permille = 0;  // this user's silence level
    bool completion_enabled = false;
    std::string voice_key;
    std::string completion_key;
    std::string peek_key;
    int hold_ms = 250;
    uint64_t settings_read_ms = 0;
  };
  Zen& zen() { return zen_; }

 private:
  TipInputModeManager input_mode_manager_;
  int32_t focus_revision_ = 0;

  // A workaround for MS Word's failure mode.
  // See https://github.com/google/mozc/issues/819 for details.
  // TODO(https://github.com/google/mozc/issues/821): Remove this workaround.
  bool use_async_lock_in_key_handler_ = false;
  Zen zen_;
};

}  // namespace tsf
}  // namespace win32
}  // namespace mozc

#endif  // MOZC_WIN32_TIP_TIP_THREAD_CONTEXT_H_
