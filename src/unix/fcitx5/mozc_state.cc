// Copyright 2012~2013, Weng Xuetian <wengxt@gmail.com>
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

#include "unix/fcitx5/mozc_state.h"

#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/stringutils.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/candidatelist.h>
#include <fcitx/event.h>
#include <fcitx/inputpanel.h>
#include <fcitx/text.h>
#include <fcitx/userinterface.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "base/process.h"
#include "base/util.h"
#include "base/vlog.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "unix/fcitx5/fcitx_key_event_handler.h"
#include "unix/fcitx5/i18nwrapper.h"
#include "unix/fcitx5/mozc_engine.h"
#include "unix/fcitx5/mozc_response_parser.h"
#include "unix/fcitx5/surrounding_text_util.h"

namespace fcitx {

MozcState::MozcState(InputContext* ic, MozcEngine* engine)
    : ic_(ic), engine_(engine), handler_(std::make_unique<KeyEventHandler>()) {
  // mozc::Logging::SetVerboseLevel(1);
  MOZC_VLOG(1) << "MozcState created.";

  if (GetClient()->EnsureConnection()) {
    UpdatePreeditMethod();
  }

  std::string error;
  mozc::commands::Output raw_response;
  if (TrySendCompositionMode(*engine_->config().initialMode, &raw_response,
                             &error)) {
    if (raw_response.has_mode()) {
      SetCompositionMode(raw_response.mode(), /*updateUI=*/false);
    }
  }
}

MozcState::~MozcState() {
  *alive_ = false;
  CancelVoice();
  MOZC_VLOG(1) << "MozcState destroyed.";
}

void MozcState::UpdatePreeditMethod() {
  mozc::config::Config config;
  if (!GetClient()->GetConfig(&config)) {
    LOG(ERROR) << "GetConfig failed";
    return;
  }
  preedit_method_ = config.has_preedit_method() ? config.preedit_method()
                                                : mozc::config::Config::ROMAN;
  std::string error;
  mozc::commands::Output raw_response;
  mozc::commands::CompositionMode mode = composition_mode_;
  if (TrySendCommand(mozc::commands::SessionCommand::GET_STATUS, &raw_response,
                     &error)) {
    if (raw_response.has_status()) {
      if (raw_response.status().activated()) {
        mode = raw_response.status().mode();
      } else {
        mode = mozc::commands::DIRECT;
      }
    }
  }
  if (mode != composition_mode_) {
    composition_mode_ = mode;
    engine_->compositionModeUpdated(ic_);
  }
}

bool MozcState::TrySendKeyEvent(InputContext* ic,
                                const mozc::commands::KeyEvent& event,
                                mozc::commands::Output* out,
                                std::string* out_error) const {
  DCHECK(out);
  DCHECK(out_error);

  // Call EnsureConnection just in case MozcState::MozcConnection() fails
  // to establish the server connection.
  auto* client = GetClient();
  if (!client->EnsureConnection()) {
    *out_error = "EnsureConnection failed";
    MOZC_VLOG(1) << "EnsureConnection failed";
    return false;
  }

  if ((composition_mode_ == mozc::commands::DIRECT) &&
      !client->IsDirectModeCommand(event)) {
    MOZC_VLOG(1) << "In DIRECT mode. Not consumed.";
    return false;  // not consumed.
  }

  mozc::commands::Context context;
  SurroundingTextInfo surrounding_text_info;
  if (GetSurroundingText(ic, &surrounding_text_info,
                         engine_->clipboardAddon())) {
    context.set_preceding_text(surrounding_text_info.preceding_text);
    context.set_following_text(surrounding_text_info.following_text);
  }

  MOZC_VLOG(1) << "TrySendKeyEvent: " << event.DebugString();
  if (!client->SendKeyWithContext(event, context, out)) {
    *out_error = "SendKey failed";
    MOZC_VLOG(1) << "ERROR";
    return false;
  }
  MOZC_VLOG(1) << "OK: " << out->DebugString();
  return true;
}

bool MozcState::TrySendClick(int32_t unique_id, mozc::commands::Output* out,
                             std::string* out_error) const {
  DCHECK(out);
  DCHECK(out_error);

  mozc::commands::SessionCommand command;
  command.set_type(mozc::commands::SessionCommand::SELECT_CANDIDATE);
  command.set_id(unique_id);
  return TrySendRawCommand(command, out, out_error);
}

bool MozcState::TrySendCompositionMode(mozc::commands::CompositionMode mode,
                                       mozc::commands::Output* out,
                                       std::string* out_error) const {
  DCHECK(out);
  DCHECK(out_error);

  mozc::commands::SessionCommand command;
  if (mode == mozc::commands::DIRECT) {
    command.set_type(mozc::commands::SessionCommand::TURN_OFF_IME);
    command.set_composition_mode(composition_mode_);
  } else {
    command.set_type(mozc::commands::SessionCommand::SWITCH_COMPOSITION_MODE);
    command.set_composition_mode(mode);
  }
  return TrySendRawCommand(command, out, out_error);
}

bool MozcState::TrySendCommand(mozc::commands::SessionCommand::CommandType type,
                               mozc::commands::Output* out,
                               std::string* out_error) const {
  DCHECK(out);
  DCHECK(out_error);

  mozc::commands::SessionCommand command;
  command.set_type(type);
  return TrySendRawCommand(command, out, out_error);
}

bool MozcState::TrySendRawCommand(const mozc::commands::SessionCommand& command,
                                  mozc::commands::Output* out,
                                  std::string* out_error) const {
  MOZC_VLOG(1) << "TrySendRawCommand: " << command.DebugString();
  if (!GetClient()->SendCommand(command, out)) {
    *out_error = "SendCommand failed";
    MOZC_VLOG(1) << "ERROR";
    return false;
  }
  MOZC_VLOG(1) << "OK: " << out->DebugString();
  return true;
}

// This function is called when users press or release a key.
bool MozcState::ProcessKeyEvent(KeySym sym, uint32_t keycode, KeyStates state,
                                bool layout_is_jp, bool is_key_up) {
  if (hold_keys_.recognizing()) {
    keys_while_recognizing_.push_back(
        {sym, keycode, state, layout_is_jp, is_key_up});
    return true;
  }
  // A press of a key that is already down is an automatic repeat.
  bool auto_repeat = false;
  if (is_key_up) {
    pressed_keys_.erase(keycode);
  } else {
    auto_repeat = !pressed_keys_.insert(keycode).second;
  }
  if (ProcessHoldKeys(sym, keycode, state, layout_is_jp, is_key_up)) {
    return true;
  }
  return ProcessKeyEventBody(sym, keycode, state, layout_is_jp, is_key_up,
                             auto_repeat);
}

bool MozcState::ProcessKeyEventBody(KeySym sym, uint32_t keycode,
                                    KeyStates state, bool layout_is_jp,
                                    bool is_key_up, bool auto_repeat) {
  auto normalized_key = Key(sym, state).normalize();
  if (displayUsage_) {
    if (is_key_up) {
      return true;
    }

    if (normalized_key.check(Key(FcitxKey_Escape))) {
      displayUsage_ = false;
      std::string error;
      mozc::commands::Output raw_response;
      if (TrySendCommand(mozc::commands::SessionCommand::NONE, &raw_response,
                         &error)) {
        return ParseResponse(raw_response);
      }
      displayUsage_ = true;
    }
    return true;
  }

  if (*engine_->config().expandMode == ExpandMode::Hotkey &&
      normalized_key.check(*engine_->config().expand)) {
    if (!title_.empty() || !description_.empty()) {
      DisplayUsage();
      return true;
    }
  }

  mozc::commands::KeyEvent event;
  std::optional<std::string> compose;
  do {
    if (!is_key_up &&
        !state.testAny(KeyStates{KeyState::Ctrl, KeyState::Super})) {
      compose = engine_->instance()->processComposeString(ic_, sym);
      if (!compose) {
        return true;
      }
      if (!compose->empty()) {
        auto length = utf8::lengthValidated(*compose);
        if (length == utf8::INVALID_LENGTH) {
          return true;
        }
        if (!handler_->GetKeyEvent(*compose, preedit_method_, layout_is_jp,
                                   &event)) {
          return false;
        }
        break;
      }
    }
    if (!handler_->GetKeyEvent(sym, keycode, state, preedit_method_,
                               layout_is_jp, is_key_up, &event)) {
      return false;
    }
  } while (false);

  if (auto_repeat) {
    event.set_is_auto_repeat(true);
  }
  std::string error;
  mozc::commands::Output raw_response;
  if (!TrySendKeyEvent(ic_, event, &raw_response, &error)) {
    // TODO(yusukes): Show |error|.
    if (compose && !compose->empty()) {
      ic_->commitString(*compose);
      Reset();
      return true;
    }
    return false;  // not consumed.
  }

  return ParseResponse(raw_response);
}

using ::mozc::zen::HoldKeys;

KeySym MozcState::HoldKeySym(HoldKeys::Key key) const {
  switch (key) {
    case HoldKeys::Key::kVoice:
      return MozcEngine::ZenKey(engine_->zenConfig().voice_key());
    case HoldKeys::Key::kCompletion:
      return MozcEngine::ZenKey(engine_->zenConfig().completion_key());
    case HoldKeys::Key::kPeek:
      return MozcEngine::ZenKey(engine_->zenConfig().peek_key());
    case HoldKeys::Key::kEnter:
      return FcitxKey_Return;
    default:
      return FcitxKey_None;
  }
}

HoldKeys::Context MozcState::HoldContext() const {
  return {.ime_on = composition_mode_ != mozc::commands::DIRECT,
          .voice_available = engine_->voiceUsed(),
          .completion_available = !completion_value_.empty(),
          .peek_available = has_peek_,
          .choosing_candidate = choosing_candidate_};
}

std::unique_ptr<EventSourceTime>& MozcState::HoldTimer(HoldKeys::Timer t) {
  return t == HoldKeys::Timer::kVoice ? voice_timer_ : tab_timer_;
}

bool MozcState::ProcessHoldKeys(KeySym sym, uint32_t keycode, KeyStates state,
                                bool layout_is_jp, bool is_key_up) {
  const bool plain = !state.testAny(
      KeyStates{KeyState::Ctrl, KeyState::Alt, KeyState::Super,
                KeyState::Shift});
  HoldKeys::Key key = HoldKeys::Key::kOther;
  if (plain && sym == HoldKeySym(HoldKeys::Key::kVoice)) {
    key = HoldKeys::Key::kVoice;
  } else if (plain && sym == HoldKeySym(HoldKeys::Key::kCompletion)) {
    key = HoldKeys::Key::kCompletion;
  } else if (sym != FcitxKey_None &&
             sym == HoldKeySym(HoldKeys::Key::kPeek)) {
    key = HoldKeys::Key::kPeek;
  } else if (sym == FcitxKey_Return || sym == FcitxKey_KP_Enter) {
    key = HoldKeys::Key::kEnter;
  }
  const HoldKeys::Effects effects =
      hold_keys_.OnKey(key, is_key_up, HoldContext());
  if (!ApplyHoldEffects(effects, layout_is_jp, keycode)) {
    return false;  // the voice could not start: the key as usual
  }
  return effects.consumed;
}

bool MozcState::ApplyHoldEffects(const HoldKeys::Effects& effects,
                                 bool layout_is_jp, uint32_t keycode) {
  for (const HoldKeys::Timer t : effects.stop_timers) {
    HoldTimer(t).reset();
  }
  if (effects.cancel_voice) {
    if (mozc::voice::VoiceInput* voice = engine_->voice()) {
      voice->Cancel();
    }
    ++voice_epoch_;
    voice_partial_.clear();
    keys_while_recognizing_.clear();
  }
  for (const HoldKeys::Key key : effects.taps) {
    // The event's own key keeps its keycode (on its release).
    TapHeldKey(key, effects.taps_release, layout_is_jp,
               effects.taps_release ? keycode : 0);
  }
  if (effects.start_voice) {
    mozc::voice::VoiceInput* voice = engine_->voice();
    // (the user's silence level as it is now)
    if (voice != nullptr) {
      voice->SetMinPeakRms(engine_->zenConfig().voice_min_level_permille() /
                           1000.0f);
    }
    if (voice == nullptr || !voice->Start()) {
      ApplyHoldEffects(hold_keys_.CancelVoice(), layout_is_jp, 0);
      return false;
    }
    StartVoice();
  }
  if (effects.finish_voice) {
    FinishVoice();
  }
  for (const HoldKeys::Timer t : effects.start_timers) {
    HoldTimer(t) = engine_->instance()->eventLoop().addTimeEvent(
        CLOCK_MONOTONIC,
        now(CLOCK_MONOTONIC) + uint64_t{1000} * engine_->voiceHoldMs(), 0,
        [this, t, layout_is_jp](EventSourceTime*, uint64_t) {
          ApplyHoldEffects(hold_keys_.OnTimer(t, HoldContext()),
                           layout_is_jp, 0);
          return true;
        });
  }
  if (effects.accept_completion && !completion_value_.empty()) {
    const std::string value = completion_value_;
    const std::string reading = completion_reading_;
    InsertSpokenText(value, reading);
  }
  if (effects.commit_peek) {
    CommitPeek();
  } else if (effects.redraw) {
    DrawAll();
  }
  return true;
}

void MozcState::TapHeldKey(HoldKeys::Key key, bool release, bool layout_is_jp,
                           uint32_t keycode) {
  const KeySym sym = HoldKeySym(key);
  if (!ProcessKeyEventBody(sym, keycode, KeyStates(), layout_is_jp,
                           /*is_key_up=*/false, /*auto_repeat=*/false)) {
    ic_->forwardKey(Key(sym), /*isRelease=*/false);
    if (release) {
      ic_->forwardKey(Key(sym), /*isRelease=*/true);
    }
  }
}

void MozcState::StartVoice() {
  const uint64_t epoch = ++voice_epoch_;
  voice_partial_.clear();
  engine_->voice()->SetPartialCallback(
      [this, epoch, alive = alive_](std::string text) {
        engine_->RunOnEventLoop([this, epoch, alive, text]() {
          if (!*alive || epoch != voice_epoch_ || !hold_keys_.listening()) {
            return;
          }
          voice_partial_ = text;
          DrawAll();
        });
      },
      /*interval_ms=*/400);
}

void MozcState::FinishVoice() {
  const uint64_t epoch = voice_epoch_;
  engine_->voice()->Finish([this, epoch, alive = alive_](std::string text) {
    engine_->RunOnEventLoop([this, epoch, alive, text]() {
      if (!*alive || epoch != voice_epoch_) {
        return;
      }
      hold_keys_.OnRecognized();
      voice_partial_.clear();
      if (!text.empty()) {
        InsertSpokenText(text);
      } else {
        DrawAll();
      }
      ReplayKeysWhileRecognizing();
    });
  });
}

void MozcState::ReplayKeysWhileRecognizing() {
  std::vector<HeldKeyEvent> keys;
  keys.swap(keys_while_recognizing_);
  for (size_t i = 0; i < keys.size(); ++i) {
    const HeldKeyEvent& k = keys[i];
    if (hold_keys_.recognizing()) {
      // The voice key again, recognized again: the rest waits for that.
      keys_while_recognizing_.insert(keys_while_recognizing_.end(),
                                     keys.begin() + i, keys.end());
      return;
    }
    if (!ProcessKeyEvent(k.sym, k.keycode, k.state, k.layout_is_jp,
                         k.is_key_up)) {
      // Not the input method's: to the application, as it would have gone.
      ic_->forwardKey(Key(k.sym, k.state, k.keycode), k.is_key_up);
    }
  }
}

void MozcState::CancelVoice() {
  // Called on reset, focus out and destruction, which draw (or not)
  // themselves.
  HoldKeys::Effects effects = hold_keys_.CancelVoice();
  effects.redraw = false;
  ApplyHoldEffects(effects, /*layout_is_jp=*/false, 0);
}

void MozcState::InsertSpokenText(const std::string& text,
                                 const std::string& reading) {
  mozc::commands::Context context;
  SurroundingTextInfo surrounding_text_info;
  if (GetSurroundingText(ic_, &surrounding_text_info,
                         engine_->clipboardAddon())) {
    context.set_preceding_text(surrounding_text_info.preceding_text);
    context.set_following_text(surrounding_text_info.following_text);
  }
  mozc::commands::SessionCommand command;
  command.set_type(mozc::commands::SessionCommand::INSERT_SPOKEN_TEXT);
  command.set_text(text);
  if (!reading.empty()) command.set_reading(reading);
  mozc::commands::Output raw_response;
  if (GetClient()->SendCommandWithContext(command, context, &raw_response)) {
    ParseResponse(raw_response);
  } else {
    DrawAll();
  }
}

void MozcState::ClearCompletion() {
  ++completion_seq_;  // drops answers on the way
  completion_reading_.clear();
  completion_value_.clear();
  ApplyHoldEffects(hold_keys_.CancelCompletion(), /*layout_is_jp=*/false, 0);
}

void MozcState::UpdateCompletion(const mozc::commands::Output& output) {
  const uint64_t seq = ++completion_seq_;
  completion_reading_.clear();
  completion_value_.clear();
  if (!engine_->completionEnabled() ||
      composition_mode_ == mozc::commands::DIRECT) {
    return;
  }
  std::string reading, display;
  if (output.has_preedit()) {
    for (const auto& segment : output.preedit().segment()) {
      if (segment.annotation() == mozc::commands::Preedit::Segment::HIGHLIGHT) {
        return;  // converting: the candidates are the choice
      }
      reading += segment.key();
      display += segment.value();
    }
    if (output.preedit().cursor() != mozc::Util::CharsLen(display)) {
      return;  // the caret is inside: a completion goes on from the end
    }
    for (const char c : reading) {
      if (absl::ascii_isalpha(static_cast<unsigned char>(c))) {
        return;  // romaji still being typed
      }
    }
  } else if (!output.has_result()) {
    return;  // completions follow a composition or a commit
  }
  std::string left;
  SurroundingTextInfo surrounding_text_info;
  if (GetSurroundingText(ic_, &surrounding_text_info,
                         engine_->clipboardAddon())) {
    left = surrounding_text_info.preceding_text;
  }
  if (output.has_result() && !absl::EndsWith(left, output.result().value())) {
    left += output.result().value();  // the application has not caught up
  }
  if (left.empty() && reading.empty()) {
    return;
  }
  RequestCompletion(
      std::move(left), std::move(reading), std::move(display),
      [this, seq, alive = alive_](std::string reading, std::string value) {
        engine_->RunOnEventLoop([this, seq, alive, reading, value]() {
          if (!*alive || seq != completion_seq_ || value.empty()) {
            return;
          }
          completion_reading_ = reading;
          completion_value_ = value;
          DrawAll();
        });
      });
}

void MozcState::CommitPeek() {
  std::string error;
  mozc::commands::Output raw_response;
  mozc::commands::SessionCommand command;
  command.set_type(peek_commit_);
  if (peek_commit_ == mozc::commands::SessionCommand::SUBMIT_CANDIDATE) {
    command.set_id(peek_candidate_id_);
  }
  if (TrySendRawCommand(command, &raw_response, &error)) {
    ParseResponse(raw_response);
  } else {
    DrawAll();
  }
}

void MozcState::SetPeek(Text preedit,
                        mozc::commands::SessionCommand::CommandType commit,
                        int32_t candidate_id) {
  peek_preedit_ = std::move(preedit);
  peek_commit_ = commit;
  peek_candidate_id_ = candidate_id;
  has_peek_ = true;
}

void MozcState::ClearPeek() {
  peek_preedit_ = Text();
  has_peek_ = false;
}

// This function is called from SCIM framework when users click the candidate
// window.
void MozcState::SelectCandidate(int32_t id) {
  if (id == kBadCandidateId) {
    LOG(ERROR) << "The clicked candidate doesn't have unique ID.";
    return;
  }
  MOZC_VLOG(1) << "select_candidate, id=" << id;

  std::string error;
  mozc::commands::Output raw_response;
  if (!TrySendClick(id, &raw_response, &error)) {
    LOG(ERROR) << "IPC failed. error=" << error;
    SetAuxString(error);
    DrawAll();
  } else {
    ParseResponse(raw_response);
  }
}

void MozcState::RefreshSuggestion() {
  if (preedit_.empty()) {
    return;  // not composing
  }
  mozc::commands::Context context;
  SurroundingTextInfo surrounding_text_info;
  if (GetSurroundingText(ic_, &surrounding_text_info,
                         engine_->clipboardAddon())) {
    context.set_preceding_text(surrounding_text_info.preceding_text);
    context.set_following_text(surrounding_text_info.following_text);
  }
  mozc::commands::SessionCommand command;
  command.set_type(mozc::commands::SessionCommand::REFRESH_SUGGESTION);
  mozc::commands::Output raw_response;
  if (GetClient()->SendCommandWithContext(command, context, &raw_response)) {
    ParseResponse(raw_response);
  }
}

// This function is called from SCIM framework.
void MozcState::Reset() {
  MOZC_VLOG(1) << "resetim";
  CancelVoice();
  ClearCompletion();
  std::string error;
  mozc::commands::Output raw_response;
  if (TrySendCommand(mozc::commands::SessionCommand::REVERT, &raw_response,
                     &error)) {
    engine_->parser()->ParseResponse(raw_response, ic_);
  }
  ClearAll();  // just in case.
  DrawAll();
  engine_->instance()->resetCompose(ic_);
}

bool MozcState::Paging(bool prev) {
  MOZC_VLOG(1) << "paging";
  std::string error;
  mozc::commands::SessionCommand::CommandType command =
      prev ? mozc::commands::SessionCommand::CONVERT_PREV_PAGE
           : mozc::commands::SessionCommand::CONVERT_NEXT_PAGE;
  mozc::commands::Output raw_response;
  if (TrySendCommand(command, &raw_response, &error)) {
    return ParseResponse(raw_response);
  }
  return false;
}

// This function is called when the ic gets focus.
void MozcState::FocusIn() {
  MOZC_VLOG(1) << "MozcState::FocusIn()";

  // Picks up user dictionary edits (only when the file changed).
  ReloadUserDictionary();
  // (and the config's for speech recognition, in case it was not watched)
  engine_->UpdateVoice();
  UpdatePreeditMethod();
  DrawAll();
}

// This function is called when the ic loses focus.
void MozcState::FocusOut(const InputContextEvent& event) {
  pressed_keys_.clear();  // releases may never arrive
  CancelVoice();
  ClearCompletion();
  MOZC_VLOG(1) << "MozcState::FocusOut()";
  std::string error;
  mozc::commands::Output raw_response;

  const auto command =
      (event.type() == EventType::InputContextSwitchInputMethod)
          ? mozc::commands::SessionCommand::SUBMIT
          : mozc::commands::SessionCommand::REVERT;

  if (TrySendCommand(command, &raw_response, &error)) {
    engine_->parser()->ParseResponse(raw_response, ic_);
  }
  ClearAll();  // just in case.
  DrawAll();
  engine_->instance()->resetCompose(ic_);
}

bool MozcState::ParseResponse(const mozc::commands::Output& raw_response) {
  auto oldMode = composition_mode_;
  ClearAll();
  const bool consumed = engine_->parser()->ParseResponse(raw_response, ic_);
  if (!consumed) {
    MOZC_VLOG(1) << "The input was not consumed by Mozc.";
  }
  OpenUrl();
  UpdateCompletion(raw_response);
  // What is shown changes by itself (a block being resized is shown in kana
  // until the keys pause): asked for again then.
  if (raw_response.has_redraw_after_ms()) {
    redraw_timer_ = engine_->instance()->eventLoop().addTimeEvent(
        CLOCK_MONOTONIC,
        now(CLOCK_MONOTONIC) +
            uint64_t{1000} *
                static_cast<uint64_t>(
                    std::max<int32_t>(1, raw_response.redraw_after_ms())),
        0, [this](EventSourceTime*, uint64_t) {
          RefreshSuggestion();
          return true;
        });
  } else {
    redraw_timer_.reset();
  }
  DrawAll();
  if (oldMode != composition_mode_ && aux_.empty() && preedit_.empty() &&
      !ic_->inputPanel().candidateList()) {
    engine_->instance()->showInputMethodInformation(ic_);
  }
  return consumed;
}

void MozcState::SetResultString(const std::string& result_string) {
  ic_->commitString(result_string);
}

void MozcState::SetPreeditInfo(Text preedit_info) {
  preedit_ = std::move(preedit_info);
}

void MozcState::SetAuxString(const std::string& str) { aux_ = str; }

void MozcState::SetCompositionMode(mozc::commands::CompositionMode mode,
                                   bool updateUI) {
  composition_mode_ = mode;
  DCHECK(composition_mode_ < mozc::commands::NUM_OF_COMPOSITIONS);
  if (updateUI) {
    engine_->compositionModeUpdated(ic_);
  }
}

void MozcState::SendCompositionMode(mozc::commands::CompositionMode mode) {
  // Send the SWITCH_COMPOSITION_MODE command.
  std::string error;
  mozc::commands::Output raw_response;
  if (TrySendCompositionMode(mode, &raw_response, &error)) {
    engine_->parser()->ParseResponse(raw_response, ic_);
  }
}

void MozcState::SetUrl(const std::string& url) { url_ = url; }

void MozcState::ClearAll() {
  SetPreeditInfo(Text());
  SetAuxString("");
  ic_->inputPanel().reset();
  choosing_candidate_ = false;
  url_.clear();
}

void MozcState::DrawAll() {
  std::string aux;
  if (!aux_.empty()) {
    aux += "[";
    aux += aux_;
    aux += "]";
  }
  if (!completion_value_.empty()) {
    // Hold Tab to accept.
    if (!aux.empty()) aux += " ";
    aux += "⇥ " + completion_value_;
  }
  Text shown = (hold_keys_.peeking() && has_peek_) ? peek_preedit_ : preedit_;
  if (hold_keys_.listening()) {
    // Listening: a microphone and what has been recognized so far, after
    // the composition.
    shown.append("🎤" + voice_partial_, TextFormatFlag::Underline);
    shown.setCursor(shown.textLength());
  }
  if (ic_->capabilityFlags().test(CapabilityFlag::Preedit)) {
    Text preedit = shown;
    if (*engine_->config().preeditCursorPositionAtBeginning) {
      preedit.setCursor(0);
    }
    ic_->inputPanel().setClientPreedit(preedit);
    if (!aux.empty()) {
      ic_->inputPanel().setAuxUp(Text(aux));
    }
  } else {
    Text preedit = shown;
    if (!preedit.empty()) {
      preedit.append(" ");
      preedit.append(aux);
      ic_->inputPanel().setPreedit(preedit);
    } else if (!aux.empty()) {
      ic_->inputPanel().setAuxUp(Text(aux));
    }
  }
  ic_->updatePreedit();
  ic_->updateUserInterface(UserInterfaceComponent::InputPanel);
}

void MozcState::OpenUrl() {
  if (url_.empty()) {
    return;
  }
  mozc::Process::OpenBrowser(url_);
  url_.clear();
}

bool MozcState::SendCommand(
    const mozc::commands::SessionCommand& session_command,
    mozc::commands::Output* new_output) {
  std::string error;
  return TrySendRawCommand(session_command, new_output, &error);
}

void MozcState::SetUsage(const std::string& title,
                         const std::string& description) {
  title_ = title;
  description_ = description;
}

void MozcState::DisplayUsage() {
  displayUsage_ = true;

  ic_->inputPanel().reset();
  auto candidateList = std::make_unique<DisplayOnlyCandidateList>();

  auto lines = stringutils::split(description_, "\n");
  candidateList->setLayoutHint(CandidateLayoutHint::Vertical);
  candidateList->setContent(lines);
  ic_->inputPanel().setCandidateList(std::move(candidateList));
  auto str = title_ + " [" + _("Press Escape to go back") + "]";
  ic_->inputPanel().setAuxUp(Text(str));
  ic_->updatePreedit();
  ic_->updateUserInterface(UserInterfaceComponent::InputPanel);
}

MozcClientInterface* MozcState::GetClient() const {
  if (!client_) {
    client_ = engine_->pool()->requestClient(ic_);
  }
  return client_.get();
}

void MozcState::ReleaseClient() { client_.reset(); }

}  // namespace fcitx
