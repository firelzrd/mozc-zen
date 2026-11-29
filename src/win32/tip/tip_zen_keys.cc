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

#include <cstdarg>
#include <cstdint>
#include <cstdio>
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
constexpr UINT_PTR kVoiceReleaseTimer = 4;  // a release of the held key
// Remote control tools send a held key as a release and a press at the same
// moment, again and again (X11's key repeat). A press whose message time is
// this close to the release makes the pair a repeat, however slow the
// repeat rate (that is the time between the pairs).
constexpr LONG kSameMomentMs = 30;
// The release is settled after this unless such a press is waiting; key
// messages are handled before the timer's (WM_TIMER comes last).
constexpr int kReleaseSettleMs = 60;
constexpr int kPollWhileTalkingMs = 200;
constexpr int kPollWhileRecognizingMs = 100;
constexpr int kMaxFailedPolls = 50;
// A Space press as the keyboard sends it (repeat count 1, scan code 0x39).
constexpr LPARAM kSpaceDownLParam = 1 | (0x39 << 16);

// Inside a held-back key sent through the usual handling (which calls us).
thread_local bool g_tapping = false;
// The usual key handling, for a release handled later (kVoiceReleaseTimer).
thread_local TipZenKeys::UsualOnKey g_usual = nullptr;
// Inside SettleRelease() from the timer: no key event to edit within.
thread_local bool g_output_async = false;

// Diagnostics: appended to %TEMP%\mozc-zen-tip.log when that file exists.
void ZenLog(const char* format, ...) {
  static const std::wstring path = [] {
    wchar_t dir[MAX_PATH] = {};
    const DWORD n = ::GetTempPathW(MAX_PATH, dir);
    return n == 0 ? std::wstring() : std::wstring(dir) + L"mozc-zen-tip.log";
  }();
  if (path.empty() ||
      ::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return;
  }
  FILE* file = nullptr;
  if (_wfopen_s(&file, path.c_str(), L"a") != 0 || file == nullptr) return;
  std::fprintf(file, "%llu %lu ", ::GetTickCount64(), ::GetCurrentThreadId());
  va_list args;
  va_start(args, format);
  std::vfprintf(file, format, args);
  va_end(args);
  std::fputc('\n', file);
  std::fclose(file);
}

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

// The microphone and what is heard after the composition (the server's
// preedit), or not.
void ShowListening(TipTextService* text_service, ITfContext* context) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  ZenLog("show listening=%d context=%d partial=%zu", zen.hold_keys.listening(),
         context != nullptr, zen.partial.size());
  if (context == nullptr) return;
  if (zen.hold_keys.listening()) {
    TipEditSession::VoiceOverlayAsync(text_service, context, /*show=*/true,
                                      zen.partial);
  } else {
    TipEditSession::VoiceOverlayAsync(text_service, context, /*show=*/false,
                                      "");
  }
}

// The voice process, started ahead of the first recording (it loads its
// model), checked now and then.
void PrepareVoice(TipTextService* text_service) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  const uint64_t now = ::GetTickCount64();
  if (zen.prepared_ms != 0 && now - zen.prepared_ms < 10000) return;
  zen.prepared_ms = now;
  voice::VoiceClient().Prepare();
}

// Does what the hold keys say; false if the recording could not start.
bool Apply(TipTextService* text_service, ITfContext* context,
           const HoldKeys::Effects& effects, TipZenKeys::UsualOnKey usual) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  ZenLog("apply cancel=%d taps=%zu start=%d finish=%d redraw=%d consumed=%d",
         effects.cancel_voice, effects.taps.size(), effects.start_voice,
         effects.finish_voice, effects.redraw, effects.consumed);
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
    // 0: the voice process is not there yet (being started); the press is
    // held back all the same, and the hold time tries again.
    zen.recording = voice::VoiceClient().Start();
    zen.partial.clear();
    zen.failed_polls = 0;
    ZenLog("start recording=%llu", zen.recording);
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
    ShowListening(text_service, context);
  }
  return true;
}

// The voice key's release that was waiting (kVoiceReleaseTimer).
void SettleRelease(TipTextService* text_service, ITfContext* context,
                   bool from_timer) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  text_service->KillZenTimer(kVoiceReleaseTimer);
  if (!zen.release_pending) return;
  zen.release_pending = false;
  zen.voice_key_down = false;
  ZenLog("release settled");
  const HoldKeys::Effects effects = zen.hold_keys.OnKey(
      HoldKeys::Key::kVoice, /*release=*/true, ContextOf(zen, /*open=*/true));
  g_output_async = from_timer;
  Apply(text_service, context, effects, g_usual);
  g_output_async = false;
}

}  // namespace

bool TipZenKeys::OnTestKey(TipTextService* text_service, ITfContext* context,
                           bool open, bool is_key_down, WPARAM wparam,
                           BOOL* eaten) {
  if (g_tapping) {
    return false;
  }
  TipThreadContext::Zen& zen = ZenOf(text_service);
  ZenLog("testkey vk=%u down=%d open=%d holding=%d listening=%d swallow=%d "
         "voice_down=%d",
         static_cast<unsigned>(wparam), is_key_down, open,
         zen.hold_keys.holding_voice(), zen.hold_keys.listening(),
         zen.swallow_voice_key, zen.voice_key_down);
  if (IsVoiceKey(wparam)) {
    if (zen.hold_keys.holding_voice() || zen.swallow_voice_key ||
        zen.voice_key_down) {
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
  if (open && is_key_down) {
    ReadSettings(text_service, context);
    if (zen.voice_enabled) PrepareVoice(text_service);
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
  ZenLog("key vk=%u down=%d time=%ld lparam=%08lx async=%04x open=%d "
         "holding=%d listening=%d swallow=%d voice_down=%d",
         static_cast<unsigned>(wparam), is_key_down, ::GetMessageTime(),
         static_cast<unsigned long>(lparam),
         static_cast<unsigned>(::GetAsyncKeyState(static_cast<int>(wparam)) &
                               0xffff),
         open,
         zen.hold_keys.holding_voice(), zen.hold_keys.listening(),
         zen.swallow_voice_key, zen.voice_key_down);
  g_usual = usual;
  if (voice_key && is_key_down && zen.swallow_released) {
    zen.swallow_released = false;
    if (::GetMessageTime() - zen.release_time <= kSameMomentMs) {
      zen.swallow_voice_key = true;  // a repeat of the swallowed press
      zen.voice_key_down = true;
      *eaten = TRUE;
      return true;
    }
  }
  if (zen.release_pending) {
    if (voice_key && is_key_down &&
        ::GetMessageTime() - zen.release_time <= kSameMomentMs) {
      // Released and pressed again at the same moment: a repeat.
      text_service->KillZenTimer(kVoiceReleaseTimer);
      zen.release_pending = false;
      *eaten = TRUE;
      return true;
    }
    SettleRelease(text_service, context, /*from_timer=*/false);  // first
  }
  if (voice_key && !is_key_down && zen.hold_keys.holding_voice()) {
    // The release waits a moment for a press that makes it a repeat.
    zen.release_pending = true;
    zen.release_time = ::GetMessageTime();
    text_service->SetZenTimer(kVoiceReleaseTimer, kReleaseSettleMs);
    *eaten = TRUE;
    return true;
  }
  if (voice_key && (zen.swallow_voice_key ||
                    (zen.voice_key_down && !zen.hold_keys.holding_voice()))) {
    // The voice input could not record this press, or ended while it is
    // held: its repeats and release are swallowed (no Space flood).
    if (!is_key_down) {
      zen.swallow_voice_key = false;
      zen.voice_key_down = false;
      zen.swallow_released = true;
      zen.release_time = ::GetMessageTime();
    }
    *eaten = TRUE;
    return true;
  }
  if (!voice_key && !zen.hold_keys.holding_voice()) {
    return false;
  }
  if (voice_key && is_key_down) {
    ReadSettings(text_service, context);
  }
  const HoldKeys::Effects effects = zen.hold_keys.OnKey(
      voice_key ? HoldKeys::Key::kVoice : HoldKeys::Key::kOther, !is_key_down,
      ContextOf(zen, open));
  Apply(text_service, context, effects, usual);
  if (voice_key) {
    // Down while the voice input has this press; up ends it.
    zen.voice_key_down = is_key_down && zen.hold_keys.holding_voice();
  }
  if (effects.consumed) {
    *eaten = TRUE;
    return true;
  }
  return false;
}

bool TipZenKeys::OutputAsync() { return g_output_async; }

bool TipZenKeys::IsTimer(UINT_PTR timer) {
  return timer == kVoiceHoldTimer || timer == kVoicePollTimer ||
         timer == kVoiceReleaseTimer;
}

void TipZenKeys::OnTimer(TipTextService* text_service, ITfContext* context,
                         UINT_PTR timer) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  if (timer == kVoiceReleaseTimer) {
    SettleRelease(text_service, context, /*from_timer=*/true);
    return;
  }
  if (timer == kVoiceHoldTimer) {
    ZenLog("hold timer recording=%llu holding=%d", zen.recording,
           zen.hold_keys.holding_voice());
    text_service->KillZenTimer(kVoiceHoldTimer);
    if (zen.hold_keys.holding_voice() && zen.recording == 0) {
      // Not recording yet (the voice process was starting): once more.
      zen.recording = voice::VoiceClient().Start();
      if (zen.recording == 0) {
        HoldKeys::Effects cancel = zen.hold_keys.CancelVoice();
        cancel.redraw = false;
        Apply(text_service, context, cancel, nullptr);
        zen.swallow_voice_key = true;  // until the release
        return;
      }
    }
    const HoldKeys::Effects effects = zen.hold_keys.OnTimer(
        HoldKeys::Timer::kVoice, ContextOf(zen, /*open=*/true));
    if (effects.redraw) {
      // Listening: the microphone shows; what is heard follows.
      text_service->SetZenTimer(kVoicePollTimer, kPollWhileTalkingMs);
      ShowListening(text_service, context);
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
  ZenLog("poll recording=%llu ok=%d done=%d partial=%zu failed=%d",
         zen.recording, state.has_value(), state.has_value() && state->done,
         state.has_value() ? state->partial.size() : 0, zen.failed_polls);
  if (!state.has_value()) {
    if (++zen.failed_polls > kMaxFailedPolls) {
      // The voice process is gone: give up on this recording.
      text_service->KillZenTimer(kVoicePollTimer);
      zen.hold_keys.OnRecognized();
      HoldKeys::Effects cancel = zen.hold_keys.CancelVoice();
      cancel.redraw = false;
      Apply(text_service, context, cancel, nullptr);
      ShowListening(text_service, context);  // hides it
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
      // The server ends the microphone with it.
      TipEditSession::InsertSpokenTextAsync(text_service, context,
                                            state->text);
    } else {
      ShowListening(text_service, context);  // hides it
    }
    return;
  }
  if (zen.hold_keys.listening() && state->partial != zen.partial) {
    zen.partial = state->partial;
    ShowListening(text_service, context);
  }
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc
