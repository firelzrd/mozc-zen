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

#include "win32/tip/tip_zen_keys.h"

#include <msctf.h>
#include <windows.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "protocol/config.pb.h"
#include "voice/voice_client.h"
#include "win32/tip/tip_edit_session.h"
#include "win32/tip/tip_private_context.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_thread_context.h"
#include "zen/hold_keys.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

using ::mozc::zen::HoldKeys;

constexpr UINT_PTR kVoiceHoldTimer = 2;  // the hold time of Space
constexpr UINT_PTR kVoicePollTimer = 3;  // asks the voice process
constexpr int kPollWhileTalkingMs = 200;
constexpr int kPollWhileRecognizingMs = 100;
constexpr int kMaxFailedPolls = 50;
// A Space press as the keyboard sends it (repeat count 1, scan code 0x39).
constexpr LPARAM kSpaceDownLParam = 1 | (0x39 << 16);

// Inside a held-back key sent through the usual handling (which calls us).
thread_local bool g_tapping = false;

bool IsDown(int vk) { return (::GetKeyState(vk) & 0x8000) != 0; }

bool IsVoiceKey(WPARAM wparam) {
  return wparam == VK_SPACE && !IsDown(VK_CONTROL) && !IsDown(VK_MENU) &&
         !IsDown(VK_SHIFT) && !IsDown(VK_LWIN) && !IsDown(VK_RWIN);
}

TipThreadContext::Zen& ZenOf(TipTextService* text_service) {
  return text_service->GetThreadContext()->zen();
}

// The voice settings (the settings tool's Mozc Zen tab), from the server
// at most every few seconds.
void ReadSettings(TipTextService* text_service, ITfContext* context) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  const uint64_t now = ::GetTickCount64();
  if (zen.settings_read_ms != 0 && now - zen.settings_read_ms < 5000) {
    return;
  }
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  config::Config config;
  if (private_context == nullptr ||
      !private_context->GetClient()->GetConfig(&config)) {
    return;
  }
  zen.settings_read_ms = now;
  const config::Config::ZenConfig& zen_config = config.zen_config();
  // Only Space for now.
  zen.voice_enabled = zen_config.voice() && zen_config.voice_key() == "space";
  zen.hold_ms = zen_config.hold_ms() > 0 ? zen_config.hold_ms() : 250;
}

HoldKeys::Context ContextOf(TipThreadContext::Zen& zen, bool open) {
  return {.ime_on = open, .voice_available = zen.voice_enabled};
}

void Redraw(TipTextService* text_service, ITfContext* context) {
  if (context != nullptr) {
    TipEditSession::RedrawAsync(text_service, context);
  }
}

// Does what the hold keys say; false if the recording could not start.
bool Apply(TipTextService* text_service, ITfContext* context,
           const HoldKeys::Effects& effects, TipZenKeys::UsualOnKey usual) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  for (const HoldKeys::Timer timer : effects.stop_timers) {
    if (timer == HoldKeys::Timer::kVoice) {
      text_service->KillZenTimer(kVoiceHoldTimer);
    }
  }
  if (effects.cancel_voice) {
    if (zen.recording != 0) {
      voice::VoiceClient().Cancel(zen.recording);
    }
    zen.recording = 0;
    zen.partial.clear();
    text_service->KillZenTimer(kVoicePollTimer);
  }
  if (usual != nullptr && context != nullptr) {
    for (const HoldKeys::Key key : effects.taps) {
      if (key != HoldKeys::Key::kVoice) continue;
      BOOL eaten = FALSE;
      g_tapping = true;
      usual(text_service, context, /*is_key_down=*/true, VK_SPACE,
            kSpaceDownLParam, &eaten);
      g_tapping = false;
    }
  }
  if (effects.start_voice) {
    zen.recording = voice::VoiceClient().Start();
    zen.partial.clear();
    zen.failed_polls = 0;
    if (zen.recording == 0) {
      // No voice process (yet: it is being started) or no microphone.
      HoldKeys::Effects cancel = zen.hold_keys.CancelVoice();
      cancel.redraw = false;
      Apply(text_service, context, cancel, nullptr);
      return false;
    }
  }
  if (effects.finish_voice && zen.recording != 0) {
    voice::VoiceClient().Finish(zen.recording);
    zen.failed_polls = 0;
    text_service->SetZenTimer(kVoicePollTimer, kPollWhileRecognizingMs);
  }
  for (const HoldKeys::Timer timer : effects.start_timers) {
    if (timer == HoldKeys::Timer::kVoice) {
      text_service->SetZenTimer(kVoiceHoldTimer, zen.hold_ms);
    }
  }
  if (effects.redraw) {
    Redraw(text_service, context);
  }
  return true;
}

}  // namespace

bool TipZenKeys::OnTestKey(TipTextService* text_service, ITfContext* context,
                           bool open, bool is_key_down, WPARAM wparam,
                           BOOL* eaten) {
  if (g_tapping) {
    return false;
  }
  TipThreadContext::Zen& zen = ZenOf(text_service);
  if (IsVoiceKey(wparam)) {
    if (zen.hold_keys.holding_voice()) {
      *eaten = TRUE;  // repeats and the release while held
      return true;
    }
    if (is_key_down && open) {
      ReadSettings(text_service, context);
      if (zen.voice_enabled) {
        *eaten = TRUE;
        return true;
      }
    }
    return false;
  }
  if (is_key_down && zen.hold_keys.holding_voice() &&
      !zen.hold_keys.listening()) {
    // Another key before the hold time: Space is sent first, then this key
    // (both in OnKey()).
    *eaten = TRUE;
    return true;
  }
  return false;
}

bool TipZenKeys::OnKey(TipTextService* text_service, ITfContext* context,
                       bool open, bool is_key_down, WPARAM wparam,
                       LPARAM lparam, BOOL* eaten, UsualOnKey usual) {
  if (g_tapping) {
    return false;
  }
  TipThreadContext::Zen& zen = ZenOf(text_service);
  const bool voice_key = IsVoiceKey(wparam);
  if (!voice_key && !zen.hold_keys.holding_voice()) {
    return false;
  }
  if (voice_key && is_key_down) {
    ReadSettings(text_service, context);
  }
  const HoldKeys::Effects effects = zen.hold_keys.OnKey(
      voice_key ? HoldKeys::Key::kVoice : HoldKeys::Key::kOther, !is_key_down,
      ContextOf(zen, open));
  if (!Apply(text_service, context, effects, usual)) {
    return false;  // Space as usual
  }
  if (effects.consumed) {
    *eaten = TRUE;
    return true;
  }
  return false;
}

bool TipZenKeys::IsTimer(UINT_PTR timer) {
  return timer == kVoiceHoldTimer || timer == kVoicePollTimer;
}

void TipZenKeys::OnTimer(TipTextService* text_service, ITfContext* context,
                         UINT_PTR timer) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  if (timer == kVoiceHoldTimer) {
    text_service->KillZenTimer(kVoiceHoldTimer);
    const HoldKeys::Effects effects = zen.hold_keys.OnTimer(
        HoldKeys::Timer::kVoice, ContextOf(zen, /*open=*/true));
    if (effects.redraw) {
      // Listening: the microphone shows; what is heard follows.
      text_service->SetZenTimer(kVoicePollTimer, kPollWhileTalkingMs);
      Redraw(text_service, context);
    }
    return;
  }
  if (timer != kVoicePollTimer) {
    return;
  }
  if (zen.recording == 0) {
    text_service->KillZenTimer(kVoicePollTimer);
    return;
  }
  const std::optional<voice::VoiceClient::State> state =
      voice::VoiceClient().Poll(zen.recording);
  if (!state.has_value()) {
    if (++zen.failed_polls > kMaxFailedPolls) {
      // The voice process is gone: give up on this recording.
      text_service->KillZenTimer(kVoicePollTimer);
      zen.hold_keys.OnRecognized();
      HoldKeys::Effects cancel = zen.hold_keys.CancelVoice();
      Apply(text_service, context, cancel, nullptr);
      Redraw(text_service, context);
    }
    return;
  }
  zen.failed_polls = 0;
  if (state->done) {
    text_service->KillZenTimer(kVoicePollTimer);
    zen.hold_keys.OnRecognized();
    zen.recording = 0;
    zen.partial.clear();
    if (!state->text.empty() && context != nullptr) {
      TipEditSession::InsertSpokenTextAsync(text_service, context,
                                            state->text);
    } else {
      Redraw(text_service, context);
    }
    return;
  }
  if (zen.hold_keys.listening() && state->partial != zen.partial) {
    zen.partial = state->partial;
    Redraw(text_service, context);
  }
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc
