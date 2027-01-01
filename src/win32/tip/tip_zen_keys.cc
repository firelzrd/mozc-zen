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

#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "voice/voice_client.h"
#include "win32/tip/tip_edit_session.h"
#include "win32/tip/tip_private_context.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_thread_context.h"
#include "zen/engine_use.h"
#include "zen/hold_keys.h"
#include "zen/peek.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

using ::mozc::commands::SessionCommand;
using ::mozc::zen::HoldKeys;

constexpr UINT_PTR kVoiceHoldTimer = 2;       // the hold time of the voice key
constexpr UINT_PTR kVoicePollTimer = 3;       // asks the voice process
constexpr UINT_PTR kReleaseTimer = 4;         // a release of a held key
constexpr UINT_PTR kCompletionHoldTimer = 5;  // the hold time of Tab
constexpr int kPollWhileTalkingMs = 200;
constexpr int kPollWhileRecognizingMs = 100;
constexpr int kMaxFailedPolls = 50;
// Remote control tools send a held key as a release and a press at the same
// moment, again and again (X11's key repeat). A press whose message time is
// this close to the release makes the pair a repeat, however slow the
// repeat rate (that is the time between the pairs).
constexpr LONG kSameMomentMs = 30;
// The release is settled after this unless such a press is waiting; key
// messages are handled before the timer's (WM_TIMER comes last).
constexpr int kReleaseSettleMs = 60;

// Inside a held-back key sent through the usual handling (which calls us).
thread_local bool g_tapping = false;
// The usual key handling, for a release handled later (kReleaseTimer).
thread_local TipZenKeys::UsualOnKey g_usual = nullptr;
// Inside SettleRelease() from the timer: no key event to edit within.
thread_local bool g_output_async = false;
// The keyboard state of a kept key sent again (KeysAfterRecognition()).
thread_local const std::array<BYTE, 256>* g_kept_key_state = nullptr;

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

// The key of a key event by its name in the settings (an X11 keysym name:
// "space", "Tab", "Henkan", "Muhenkan", "Shift_R", "Shift_L", "Control_R",
// "Alt_R").
bool IsKeyNamed(std::string_view name, WPARAM wparam, LPARAM lparam) {
  const int scan = static_cast<int>((lparam >> 16) & 0xff);
  const bool extended = ((lparam >> 24) & 1) != 0;
  if (name == "space") return wparam == VK_SPACE;
  if (name == "Tab") return wparam == VK_TAB;
  if (name == "Henkan") return wparam == VK_CONVERT;
  if (name == "Muhenkan") return wparam == VK_NONCONVERT;
  if (name == "Shift_R") {
    return wparam == VK_RSHIFT || (wparam == VK_SHIFT && scan == 0x36);
  }
  if (name == "Shift_L") {
    return wparam == VK_LSHIFT || (wparam == VK_SHIFT && scan == 0x2a);
  }
  if (name == "Control_R") {
    return wparam == VK_RCONTROL || (wparam == VK_CONTROL && extended);
  }
  if (name == "Alt_R") {
    return wparam == VK_RMENU || (wparam == VK_MENU && extended);
  }
  return false;
}

// No modifier is down (but the key itself, when it is one).
bool IsPlain(WPARAM wparam) {
  const auto other_down = [wparam](int vk, int left, int right) {
    return wparam != static_cast<WPARAM>(vk) &&
           wparam != static_cast<WPARAM>(left) &&
           wparam != static_cast<WPARAM>(right) && IsDown(vk);
  };
  return !other_down(VK_CONTROL, VK_LCONTROL, VK_RCONTROL) &&
         !other_down(VK_MENU, VK_LMENU, VK_RMENU) &&
         !other_down(VK_SHIFT, VK_LSHIFT, VK_RSHIFT) && !IsDown(VK_LWIN) &&
         !IsDown(VK_RWIN);
}

TipThreadContext::Zen& ZenOf(TipTextService* text_service) {
  return text_service->GetThreadContext()->zen();
}

// The settings (the settings tool's Mozc Zen tab), from the server at most
// every few seconds.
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
  zen.voice_key = zen_config.voice_key();
  zen.completion_key = zen_config.completion_key();
  zen.peek_key = zen_config.peek_key();
  // The voice process runs while speech recognition is wanted (it ends
  // itself when it is not); this user's switch says whether its keys send
  // it requests (zen/engine_use.h). Turned on (the settings dialog's OK or
  // Apply): the voice process is started at the next key.
  const bool voice_engine = zen::VoiceEngineWanted(zen_config);
  if (voice_engine && !zen.voice_engine) zen.prepared_ms = 0;
  zen.voice_engine = voice_engine;
  zen.voice_enabled = zen::VoiceUsed(zen_config) && !zen.voice_key.empty();
  zen.completion_enabled = zen::ZenzUsed(zen_config) &&
                           zen_config.completion() &&
                           !zen.completion_key.empty();
  zen.hold_ms = zen_config.hold_ms() > 0 ? zen_config.hold_ms() : 250;
  zen.voice_min_level_permille = zen_config.voice_min_level_permille();
}

// What the key is to the hold keys.
HoldKeys::Key KeyOf(const TipThreadContext::Zen& zen, WPARAM wparam,
                    LPARAM lparam) {
  if (zen.voice_enabled && IsKeyNamed(zen.voice_key, wparam, lparam) &&
      IsPlain(wparam)) {
    return HoldKeys::Key::kVoice;
  }
  if (zen.completion_enabled &&
      IsKeyNamed(zen.completion_key, wparam, lparam) && IsPlain(wparam)) {
    return HoldKeys::Key::kCompletion;
  }
  if (!zen.peek_key.empty() && IsKeyNamed(zen.peek_key, wparam, lparam)) {
    return HoldKeys::Key::kPeek;
  }
  if (wparam == VK_RETURN) return HoldKeys::Key::kEnter;
  return HoldKeys::Key::kOther;
}

// The completion and the peek of the last output (unless that shows the
// peek or the microphone already), and what the hold keys need to know.
HoldKeys::Context ContextOf(TipTextService* text_service, ITfContext* context,
                            bool open) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  TipPrivateContext* private_context =
      context == nullptr ? nullptr : text_service->GetPrivateContext(context);
  if (private_context != nullptr && !zen.peek_shown && !zen.voice_shown) {
    const commands::Output& output = private_context->last_output();
    zen.completion_reading = output.zen_completion().reading();
    zen.completion_value = output.zen_completion().value();
    zen.choosing_candidate = output.has_candidate_window() &&
                             zen::ChoosingCandidate(output.candidate_window());
    const std::optional<zen::Peek> peek = zen::ReadPeek(output);
    zen.has_peek = peek.has_value();
    if (peek.has_value()) {
      zen.peek_text = peek->text;
      zen.peek_commit = peek->commit;
      zen.peek_candidate_id = peek->candidate_id;
    }
  }
  return {.ime_on = open,
          .voice_available = zen.voice_enabled,
          .completion_available = !zen.completion_value.empty(),
          .peek_available = zen.has_peek,
          .choosing_candidate = zen.choosing_candidate};
}

void SendZenCommand(TipTextService* text_service, ITfContext* context,
                    SessionCommand::CommandType type,
                    const std::string* text = nullptr) {
  if (context == nullptr) return;
  SessionCommand command;
  command.set_type(type);
  if (text != nullptr) command.set_text(*text);
  TipEditSession::ZenCommandAsync(text_service, context, command);
}

// What the server shows over the composition: the peek in its place, the
// microphone and what is heard after it.
void Redraw(TipTextService* text_service, ITfContext* context) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  ZenLog("redraw peeking=%d listening=%d context=%d", zen.hold_keys.peeking(),
         zen.hold_keys.listening(), context != nullptr);
  const bool peek = zen.hold_keys.peeking() && zen.has_peek;
  if (peek != zen.peek_shown) {
    zen.peek_shown = peek;
    SendZenCommand(text_service, context,
                   peek ? SessionCommand::SHOW_PEEK : SessionCommand::HIDE_PEEK,
                   peek ? &zen.peek_text : nullptr);
  }
  if (zen.hold_keys.listening()) {
    zen.voice_shown = true;
    SendZenCommand(text_service, context, SessionCommand::SHOW_VOICE_OVERLAY,
                   &zen.partial);
  } else if (zen.voice_shown) {
    zen.voice_shown = false;
    SendZenCommand(text_service, context, SessionCommand::HIDE_VOICE_OVERLAY);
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

// Sends a held-back key's press through the usual handling.
void Tap(TipTextService* text_service, ITfContext* context,
         TipZenKeys::UsualOnKey usual, WPARAM wparam, LPARAM lparam) {
  if (usual == nullptr || context == nullptr || wparam == 0) return;
  BOOL eaten = FALSE;
  g_tapping = true;
  usual(text_service, context, /*is_key_down=*/true, wparam, lparam, &eaten);
  g_tapping = false;
}

// The recording is being recognized, or is about to be (the voice key's
// release waits a moment, kReleaseTimer).
bool Recognizing(const TipThreadContext::Zen& zen) {
  return zen.hold_keys.recognizing() ||
         (zen.release_pending && zen.pending_key == HoldKeys::Key::kVoice &&
          zen.hold_keys.listening());
}

// Whether this key event waits for the recognized text (T1,
// zen/hold_keys.h; Zen::keys_while_recognizing). A press also while the
// voice key's release waits a moment: it is settled first.
bool WaitsForTheVoice(const TipThreadContext::Zen& zen, bool is_key_down,
                      WPARAM wparam) {
  return zen.hold_keys.Waits(static_cast<uint32_t>(wparam), !is_key_down) ||
         (is_key_down && Recognizing(zen));
}

// Sends `command` now (not in an edit session to come), so that keys sent
// right after it reach the server after it; its output is shown in an edit
// session (as a held-back key's from a timer).
void SendZenCommandNow(TipTextService* text_service, ITfContext* context,
                       const SessionCommand& command) {
  if (context == nullptr) return;
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (private_context == nullptr) return;
  commands::Output output;
  if (private_context->GetClient()->SendCommand(command, &output)) {
    TipEditSession::OnOutputReceivedAsync(text_service, context, output);
  }
}

// Does what the hold keys say.
void Apply(TipTextService* text_service, ITfContext* context,
           const HoldKeys::Effects& effects, TipZenKeys::UsualOnKey usual) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  ZenLog("apply cancel=%d taps=%zu start=%d finish=%d accept=%d peek=%d "
         "redraw=%d consumed=%d",
         effects.cancel_voice, effects.taps.size(), effects.start_voice,
         effects.finish_voice, effects.accept_completion, effects.commit_peek,
         effects.redraw, effects.consumed);
  for (const HoldKeys::Timer timer : effects.stop_timers) {
    text_service->KillZenTimer(timer == HoldKeys::Timer::kVoice
                                   ? kVoiceHoldTimer
                                   : kCompletionHoldTimer);
  }
  if (effects.cancel_voice) {
    if (zen.recording != 0) {
      voice::VoiceClient().Cancel(zen.recording);
    }
    zen.recording = 0;
    zen.partial.clear();
    text_service->KillZenTimer(kVoicePollTimer);
    zen.keys_while_recognizing.clear();
  }
  for (const HoldKeys::Key key : effects.taps) {
    if (key == HoldKeys::Key::kVoice) {
      Tap(text_service, context, usual, zen.voice_wparam, zen.voice_lparam);
    } else if (key == HoldKeys::Key::kCompletion) {
      Tap(text_service, context, usual, zen.completion_wparam,
          zen.completion_lparam);
    }
  }
  if (effects.start_voice) {
    // 0: the voice process is not there yet (being started); the press is
    // held back all the same, and the hold time tries again.
    zen.recording = voice::VoiceClient().Start(zen.voice_min_level_permille);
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
    text_service->SetZenTimer(timer == HoldKeys::Timer::kVoice
                                  ? kVoiceHoldTimer
                                  : kCompletionHoldTimer,
                              zen.hold_ms);
  }
  if (effects.accept_completion && !zen.completion_value.empty() &&
      context != nullptr) {
    SessionCommand command;
    command.set_type(SessionCommand::INSERT_SPOKEN_TEXT);
    command.set_text(zen.completion_value);
    command.set_reading(zen.completion_reading);
    TipEditSession::ZenCommandAsync(text_service, context, command);
    zen.completion_value.clear();
    zen.completion_accepted = true;
  }
  if (effects.commit_peek && zen.has_peek && context != nullptr) {
    // The commit ends the peek on the server.
    zen.peek_shown = false;
    SessionCommand command;
    command.set_type(zen.peek_commit);
    if (zen.peek_commit == SessionCommand::SUBMIT_CANDIDATE) {
      command.set_id(zen.peek_candidate_id);
    }
    TipEditSession::ZenCommandAsync(text_service, context, command);
  } else if (effects.redraw) {
    Redraw(text_service, context);
  }
}

// The release of a held key that was waiting (kReleaseTimer).
void SettleRelease(TipTextService* text_service, ITfContext* context,
                   bool from_timer) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  text_service->KillZenTimer(kReleaseTimer);
  if (!zen.release_pending) return;
  zen.release_pending = false;
  if (zen.pending_key == HoldKeys::Key::kVoice) zen.voice_key_down = false;
  if (zen.pending_key == HoldKeys::Key::kCompletion) {
    zen.swallow_completion_key = zen.completion_accepted;
    zen.completion_accepted = false;
  }
  ZenLog("release settled key=%d", static_cast<int>(zen.pending_key));
  const HoldKeys::Effects effects = zen.hold_keys.OnKey(
      zen.pending_key, /*release=*/true,
      ContextOf(text_service, context, /*open=*/true));
  g_output_async = from_timer;
  Apply(text_service, context, effects, g_usual);
  g_output_async = false;
}

// The recognition ended: its text (`text`; null or empty: none) and then
// the keys that waited for it, as typed, each reaching the server after it.
void KeysAfterRecognition(TipTextService* text_service, ITfContext* context,
                          const std::string* text) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  std::vector<TipThreadContext::Zen::KeptKey> keys;
  keys.swap(zen.keys_while_recognizing);
  if (text != nullptr && !text->empty()) {
    // The server ends the microphone with it.
    zen.voice_shown = false;
    SessionCommand command;
    command.set_type(SessionCommand::INSERT_SPOKEN_TEXT);
    command.set_text(*text);
    SendZenCommandNow(text_service, context, command);
  } else if (zen.voice_shown) {
    zen.voice_shown = false;
    SessionCommand command;
    command.set_type(SessionCommand::HIDE_VOICE_OVERLAY);
    SendZenCommandNow(text_service, context, command);
  }
  ZenLog("keys after the recognition: %zu", keys.size());
  g_output_async = true;  // from a timer: no key event to edit in
  for (const TipThreadContext::Zen::KeptKey& key : keys) {
    // With the modifiers as they were when it was pressed.
    g_kept_key_state = &key.key_state;
    Tap(text_service, context, g_usual, key.wparam, key.lparam);
    g_kept_key_state = nullptr;
  }
  g_output_async = false;
}

bool Holding(const TipThreadContext::Zen& zen, HoldKeys::Key key) {
  return key == HoldKeys::Key::kVoice ? zen.hold_keys.holding_voice()
                                      : zen.hold_keys.holding_completion();
}

// At a key down with the input method on: the settings (read again at most
// every few seconds), and the voice process if speech recognition is used.
// From both the test and the key itself: an application may send a key
// without testing it first (TSF), and the settings must not depend on that.
void Refresh(TipTextService* text_service, ITfContext* context, bool open,
             bool is_key_down) {
  if (!open || !is_key_down) return;
  ReadSettings(text_service, context);
  if (ZenOf(text_service).voice_engine) PrepareVoice(text_service);
}

}  // namespace

bool TipZenKeys::OnTestKey(TipTextService* text_service, ITfContext* context,
                           bool open, bool is_key_down, WPARAM wparam,
                           LPARAM lparam, BOOL* eaten) {
  if (g_tapping) {
    return false;
  }
  TipThreadContext::Zen& zen = ZenOf(text_service);
  Refresh(text_service, context, open, is_key_down);
  const HoldKeys::Key key = KeyOf(zen, wparam, lparam);
  ZenLog("testkey vk=%u lparam=%08lx down=%d key=%d open=%d",
         static_cast<unsigned>(wparam), static_cast<unsigned long>(lparam),
         is_key_down, static_cast<int>(key), open);
  if (WaitsForTheVoice(zen, is_key_down, wparam)) {
    *eaten = TRUE;  // kept in OnKey()
    return true;
  }
  bool eat = false;
  switch (key) {
    case HoldKeys::Key::kVoice:
      eat = zen.hold_keys.holding_voice() || zen.swallow_voice_key ||
            zen.voice_key_down || zen.swallow_released ||
            (zen.release_pending && zen.pending_key == key) ||
            (is_key_down && open &&
             !ContextOf(text_service, context, open).choosing_candidate);
      break;
    case HoldKeys::Key::kCompletion:
      eat = zen.hold_keys.holding_completion() || zen.swallow_completion_key ||
            (zen.release_pending && zen.pending_key == key) ||
            (is_key_down && open &&
             ContextOf(text_service, context, open).completion_available);
      break;
    case HoldKeys::Key::kEnter:
      eat = is_key_down && zen.hold_keys.peeking() && zen.has_peek;
      break;
    case HoldKeys::Key::kPeek: {
      // Handled here: a modifier's release may not come to OnKey() (the
      // usual test does not take it). The key goes on as usual.
      const HoldKeys::Effects effects = zen.hold_keys.OnKey(
          key, !is_key_down, ContextOf(text_service, context, open));
      Apply(text_service, context, effects, nullptr);
      break;
    }
    default:
      // Another key while one is held back: that one is sent first, then
      // this key (both in OnKey()).
      eat = is_key_down &&
            ((zen.hold_keys.holding_voice() && !zen.hold_keys.listening()) ||
             zen.hold_keys.holding_completion());
  }
  if (eat) {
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
  // Also here: some applications (and some states of one) give the key
  // without testing it first.
  Refresh(text_service, context, open, is_key_down);
  const HoldKeys::Key key = KeyOf(zen, wparam, lparam);
  ZenLog("key vk=%u down=%d key=%d time=%ld open=%d holding=%d/%d "
         "listening=%d peeking=%d swallow=%d voice_down=%d pending=%d",
         static_cast<unsigned>(wparam), is_key_down, static_cast<int>(key),
         ::GetMessageTime(), open, zen.hold_keys.holding_voice(),
         zen.hold_keys.holding_completion(), zen.hold_keys.listening(),
         zen.hold_keys.peeking(), zen.swallow_voice_key, zen.voice_key_down,
         zen.release_pending);
  g_usual = usual;
  const bool held_key =
      key == HoldKeys::Key::kVoice || key == HoldKeys::Key::kCompletion;
  // The completion key that accepted a completion, still held (its repeats).
  if (zen.swallow_completion_key) {
    if (key != HoldKeys::Key::kCompletion) {
      zen.swallow_completion_key = !is_key_down;
    } else if (!is_key_down) {
      zen.release_time = ::GetMessageTime();
      *eaten = TRUE;
      return true;
    } else if (::GetMessageTime() - zen.release_time < zen.hold_ms) {
      *eaten = TRUE;
      return true;
    } else {
      zen.swallow_completion_key = false;  // pressed again
    }
  }
  // A held key's repeat as a release and a press (remote control tools).
  if (key == HoldKeys::Key::kVoice && is_key_down && zen.swallow_released) {
    zen.swallow_released = false;
    if (::GetMessageTime() - zen.release_time <= kSameMomentMs) {
      zen.swallow_voice_key = true;  // a repeat of the swallowed press
      zen.voice_key_down = true;
      *eaten = TRUE;
      return true;
    }
  }
  if (zen.release_pending) {
    if (key == zen.pending_key && is_key_down &&
        ::GetMessageTime() - zen.release_time <= kSameMomentMs) {
      // Released and pressed again at the same moment: a repeat.
      text_service->KillZenTimer(kReleaseTimer);
      zen.release_pending = false;
      *eaten = TRUE;
      return true;
    }
    SettleRelease(text_service, context, /*from_timer=*/false);  // first
  }
  if (WaitsForTheVoice(zen, is_key_down, wparam)) {
    zen.hold_keys.Keep(static_cast<uint32_t>(wparam), !is_key_down);
    if (is_key_down) {
      TipThreadContext::Zen::KeptKey kept = {wparam, lparam, {}};
      ::GetKeyboardState(kept.key_state.data());
      zen.keys_while_recognizing.push_back(kept);
    }
    *eaten = TRUE;
    return true;
  }
  if (held_key && !is_key_down && Holding(zen, key)) {
    // The release waits a moment for a press that makes it a repeat.
    zen.release_pending = true;
    zen.pending_key = key;
    zen.release_time = ::GetMessageTime();
    text_service->SetZenTimer(kReleaseTimer, kReleaseSettleMs);
    *eaten = TRUE;
    return true;
  }
  if (key == HoldKeys::Key::kPeek) {
    return false;  // done in OnTestKey(); as usual
  }
  if (key == HoldKeys::Key::kVoice &&
      (zen.swallow_voice_key ||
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
  if (key == HoldKeys::Key::kOther && !zen.hold_keys.holding_voice() &&
      !zen.hold_keys.holding_completion() && !zen.hold_keys.peeking()) {
    return false;  // nothing of Mozc Zen's
  }
  if (is_key_down && key == HoldKeys::Key::kVoice) {
    zen.voice_wparam = wparam;
    zen.voice_lparam = lparam;
  } else if (is_key_down && key == HoldKeys::Key::kCompletion) {
    zen.completion_wparam = wparam;
    zen.completion_lparam = lparam;
  }
  const HoldKeys::Effects effects = zen.hold_keys.OnKey(
      key, !is_key_down, ContextOf(text_service, context, open));
  Apply(text_service, context, effects, usual);
  if (key == HoldKeys::Key::kVoice) {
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

void TipZenKeys::KeptKeyState(BYTE key_state[256]) {
  if (g_kept_key_state == nullptr) return;
  // Only the modifiers: the locks are as they are now (the usual handling
  // may write the state back to unlock the kana lock).
  for (const int vk : {VK_SHIFT, VK_LSHIFT, VK_RSHIFT, VK_CONTROL,
                       VK_LCONTROL, VK_RCONTROL, VK_MENU, VK_LMENU,
                       VK_RMENU}) {
    key_state[vk] = (*g_kept_key_state)[vk];
  }
}

bool TipZenKeys::IsTimer(UINT_PTR timer) {
  return timer == kVoiceHoldTimer || timer == kVoicePollTimer ||
         timer == kReleaseTimer || timer == kCompletionHoldTimer;
}

void TipZenKeys::OnTimer(TipTextService* text_service, ITfContext* context,
                         UINT_PTR timer) {
  TipThreadContext::Zen& zen = ZenOf(text_service);
  if (timer == kReleaseTimer) {
    SettleRelease(text_service, context, /*from_timer=*/true);
    return;
  }
  if (timer == kCompletionHoldTimer) {
    text_service->KillZenTimer(kCompletionHoldTimer);
    const HoldKeys::Effects effects = zen.hold_keys.OnTimer(
        HoldKeys::Timer::kCompletion,
        {.ime_on = true,
         .voice_available = zen.voice_enabled,
         .completion_available = !zen.completion_value.empty(),
         .peek_available = zen.has_peek,
         .choosing_candidate = zen.choosing_candidate});
    Apply(text_service, context, effects, g_usual);
    return;
  }
  if (timer == kVoiceHoldTimer) {
    ZenLog("hold timer recording=%llu holding=%d", zen.recording,
           zen.hold_keys.holding_voice());
    text_service->KillZenTimer(kVoiceHoldTimer);
    if (zen.hold_keys.holding_voice() && zen.recording == 0) {
      // Not recording yet (the voice process was starting): once more.
      zen.recording =
          voice::VoiceClient().Start(zen.voice_min_level_permille);
      if (zen.recording == 0) {
        HoldKeys::Effects cancel = zen.hold_keys.CancelVoice();
        cancel.redraw = false;
        Apply(text_service, context, cancel, nullptr);
        zen.swallow_voice_key = true;  // until the release
        return;
      }
    }
    const HoldKeys::Effects effects = zen.hold_keys.OnTimer(
        HoldKeys::Timer::kVoice,
        {.ime_on = true, .voice_available = zen.voice_enabled});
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
      KeysAfterRecognition(text_service, context, nullptr);
      HoldKeys::Effects cancel = zen.hold_keys.CancelVoice();
      cancel.redraw = false;
      Apply(text_service, context, cancel, nullptr);
      Redraw(text_service, context);  // hides the microphone
    }
    return;
  }
  zen.failed_polls = 0;
  if (state->done) {
    text_service->KillZenTimer(kVoicePollTimer);
    zen.hold_keys.OnRecognized();
    zen.recording = 0;
    zen.partial.clear();
    if (!zen.keys_while_recognizing.empty()) {
      KeysAfterRecognition(text_service, context, &state->text);
    } else if (!state->text.empty() && context != nullptr) {
      // The server ends the microphone with it.
      zen.voice_shown = false;
      SessionCommand command;
      command.set_type(SessionCommand::INSERT_SPOKEN_TEXT);
      command.set_text(state->text);
      TipEditSession::ZenCommandAsync(text_service, context, command);
    } else {
      Redraw(text_service, context);  // hides the microphone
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
