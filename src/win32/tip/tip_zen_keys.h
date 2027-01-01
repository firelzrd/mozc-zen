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

#ifndef MOZC_WIN32_TIP_TIP_ZEN_KEYS_H_
#define MOZC_WIN32_TIP_TIP_ZEN_KEYS_H_

// Mozc Zen's keys that act when held, in the TIP (zen/hold_keys.h): holding
// the voice key (Space) records speech through the voice process
// (voice/voice_client.h) and inserts what it recognized; holding the
// completion key (Tab) inserts the completion the server shows after the
// composition (Output.zen_completion); holding the peek key (right Shift)
// shows the composition's other form, which Enter commits. A short press of
// Space or Tab is the key as usual. What is shown over the composition (the
// microphone and what is heard, the peek) comes from the server's preedit
// (SHOW_VOICE_OVERLAY, SHOW_PEEK), so that what the TIP keeps is what is
// shown.

#include <msctf.h>
#include <windows.h>

#include "win32/tip/tip_text_service.h"

namespace mozc {
namespace win32 {
namespace tsf {

class TipZenKeys {
 public:
  // The usual key handling (tip_keyevent_handler.cc), for the keys held
  // back and for what is not Mozc Zen's.
  using UsualOnKey = HRESULT (*)(TipTextService* text_service,
                                 ITfContext* context, bool is_key_down,
                                 WPARAM wparam, LPARAM lparam, BOOL* eaten);

  // TSF's test before OnKey(): true if the key is Mozc Zen's (`eaten` set).
  // `open`: the IME is on.
  static bool OnTestKey(TipTextService* text_service, ITfContext* context,
                        bool open, bool is_key_down, WPARAM wparam,
                        LPARAM lparam, BOOL* eaten);
  // The key: true if handled here (`eaten` set); false: the usual handling.
  static bool OnKey(TipTextService* text_service, ITfContext* context,
                    bool open, bool is_key_down, WPARAM wparam, LPARAM lparam,
                    BOOL* eaten, UsualOnKey usual);

  // The task window's timers (TipTextService::SetZenTimer()).
  static bool IsTimer(UINT_PTR timer);
  // True while a held-back key goes through the usual handling outside a
  // key event (from a timer): its output needs an async edit session.
  static bool OutputAsync();
  // The usual handling of a key pressed while the voice was recognized, sent
  // again after its text: the modifiers in `key_state` (GetKeyboardState()'s)
  // become the ones of when it was pressed. Otherwise unchanged.
  static void KeptKeyState(BYTE key_state[256]);
  // `context`: the focused one (may be null).
  static void OnTimer(TipTextService* text_service, ITfContext* context,
                      UINT_PTR timer);
};

}  // namespace tsf
}  // namespace win32
}  // namespace mozc

#endif  // MOZC_WIN32_TIP_TIP_ZEN_KEYS_H_
