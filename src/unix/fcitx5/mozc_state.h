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

#ifndef MOZC_UNIX_FCITX_FCITX_MOZC_H_
#define MOZC_UNIX_FCITX_FCITX_MOZC_H_

#include <fcitx-utils/event.h>
#include <fcitx-utils/key.h>
#include <fcitx/event.h>
#include <fcitx/inputcontextproperty.h>
#include <fcitx/text.h>

#include <cstdint>
#include <memory>
#include <set>
#include <vector>
#include <string>
#include <utility>

#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "unix/fcitx5/mozc_client_interface.h"
#include "zen/hold_keys.h"

namespace fcitx {
inline const int32_t kBadCandidateId = -12345;
class MozcConnectionInterface;
class MozcResponseParser;
class KeyTranslator;
class KeyEventHandler;
class MozcEngine;

class MozcState : public InputContextProperty {
 public:
  // This constructor is used by unittests.
  MozcState(InputContext* ic, MozcEngine* engine);
  MozcState(const MozcState&) = delete;
  virtual ~MozcState();

  void UpdatePreeditMethod();

  bool ProcessKeyEvent(KeySym sym, uint32_t keycode, KeyStates state,
                       bool layout_is_jp, bool is_key_up);
  void SelectCandidate(int idx);
  void Reset();

  // Asks Mozc to recompute the suggestion of the current composition (a
  // background model has a newer result) and redraws.
  void RefreshSuggestion();
  void FocusIn();
  void FocusOut(const InputContextEvent& event);
  bool Paging(bool prev);

  // Functions called by the MozcResponseParser class to update UI.

  // Displays a 'result' (aka 'commit string') on FCITX UI.
  void SetResultString(const std::string& result_string);
  // Displays a 'preedit' string on FCITX UI. This function takes ownership
  // of preedit_info. If the parameter is NULL, hides the string currently
  // displayed.
  void SetPreeditInfo(Text preedit_info);
  // Sets what right Shift shows and how Enter commits it then.
  void SetPeek(Text preedit, mozc::commands::SessionCommand::CommandType commit,
               int32_t candidate_id = 0);
  void ClearPeek();
  // Displays an auxiliary message (e.g., an error message, a title of
  // candidate window). If the string is empty (""), hides the message
  // currently being displayed.
  void SetAuxString(const std::string& str);
  // The candidate window shown was opened with Space (conversion or the
  // whole-sentence predictions; not the suggestions shown while typing):
  // holding the voice key goes through the candidates.
  void SetChoosingCandidate(bool choosing) { choosing_candidate_ = choosing; }
  // Sets a current composition mode (e.g., Hankaku Katakana).
  void SetCompositionMode(mozc::commands::CompositionMode mode,
                          bool updateUI = true);

  void SendCompositionMode(mozc::commands::CompositionMode mode);

  // Sets the url to be opened by the default browser.
  void SetUrl(const std::string& url);

  const std::string& GetIconFile(std::string key);

  mozc::commands::CompositionMode GetCompositionMode() {
    return composition_mode_;
  }

  MozcClientInterface* GetClient() const;
  void ReleaseClient();

  bool SendCommand(const mozc::commands::SessionCommand& session_command,
                   mozc::commands::Output* new_output);

  void SetUsage(const std::string& title, const std::string& description);

  void DrawAll();

 private:
  void DisplayUsage();
  // Sends key event to the server. If the IPC succeeds, returns true and the
  // response is stored on 'out' (and 'out_error' is not modified). If the IPC
  // fails, returns false and the error message is stored on 'out_error'. In
  // this case, 'out' is not modified.
  bool TrySendKeyEvent(InputContext* ic, const mozc::commands::KeyEvent& event,
                       mozc::commands::Output* out,
                       std::string* out_error) const;

  // Sends 'mouse click on the candidate window' event to the server.
  bool TrySendClick(int32_t unique_id, mozc::commands::Output* out,
                    std::string* out_error) const;

  // Sends composition mode to the server.
  bool TrySendCompositionMode(mozc::commands::CompositionMode mode,
                              mozc::commands::Output* out,
                              std::string* out_error) const;

  // Sends a command to the server.
  bool TrySendCommand(mozc::commands::SessionCommand::CommandType type,
                      mozc::commands::Output* out,
                      std::string* out_error) const;

  bool TrySendRawCommand(const mozc::commands::SessionCommand& command,
                         mozc::commands::Output* out,
                         std::string* out_error) const;

  // Parses the response from mozc_server. Returns whether the server consumes
  // the input or not (true means 'consumed').
  bool ParseResponse(const mozc::commands::Output& raw_response);

  void ClearAll();
  void DrawPreeditInfo();
  void DrawAux();

  // Open url_ with a default browser.
  void OpenUrl();

  InputContext* ic_;
  MozcEngine* engine_;
  mutable std::shared_ptr<MozcClientInterface> client_;

  mozc::commands::CompositionMode composition_mode_ = mozc::commands::HIRAGANA;
  mozc::config::Config::PreeditMethod preedit_method_ =
      mozc::config::Config::ROMAN;
  const std::unique_ptr<KeyEventHandler> handler_;

  bool displayUsage_ = false;
  Text preedit_;

  // Right-Shift "peek": while right Shift is held the preedit shows the other
  // form (the reading when a conversion is shown, the conversion when kana is
  // shown), and Enter commits what is shown.
  Text peek_preedit_;
  bool has_peek_ = false;
  mozc::commands::SessionCommand::CommandType peek_commit_ =
      mozc::commands::SessionCommand::NONE;
  int32_t peek_candidate_id_ = 0;
  // Cleared with the candidate window (ClearAll()).
  bool choosing_candidate_ = false;
  // Keys held down (by keycode), to mark automatic repeats.
  std::set<uint32_t> pressed_keys_;
  // The keys that act when held (zen/hold_keys.h): voice input, the
  // completion and the peek. Returns true if the key is consumed.
  bool ProcessHoldKeys(KeySym sym, uint32_t keycode, KeyStates state,
                       bool layout_is_jp, bool is_key_up);
  mozc::zen::HoldKeys::Context HoldContext() const;
  KeySym HoldKeySym(mozc::zen::HoldKeys::Key key) const;
  // Does what the hold keys say; false if the voice could not start (the
  // key then goes on as usual).
  bool ApplyHoldEffects(const mozc::zen::HoldKeys::Effects& effects,
                        bool layout_is_jp, uint32_t keycode);
  // A key that was held back, sent now (with its release if `release`).
  void TapHeldKey(mozc::zen::HoldKeys::Key key, bool release,
                  bool layout_is_jp, uint32_t keycode);
  void StartVoice();
  void FinishVoice();
  void CommitPeek();
  std::unique_ptr<EventSourceTime>& HoldTimer(mozc::zen::HoldKeys::Timer t);
  mozc::zen::HoldKeys hold_keys_;

  // Key handling after the voice input and the peek.
  bool ProcessKeyEventBody(KeySym sym, uint32_t keycode, KeyStates state,
                           bool layout_is_jp, bool is_key_up, bool auto_repeat);

  // Voice input: holding Space (no modifiers, IME on) for voiceHoldMs()
  // records from the microphone until it is released; the recognized text
  // goes at the end of the composition. A shorter press is a Space press
  // (sent on release). Recording starts on the press, so the beginning of
  // the speech is kept.
  void CancelVoice();
  // INSERT_SPOKEN_TEXT; `reading` empty: found by the engine.
  void InsertSpokenText(const std::string& text,
                        const std::string& reading = "");

  // Next-phrase completion: after each response a continuation of the
  // composition (or of the text just committed) is asked for in the
  // background and shown above the candidates; holding Tab (as long as
  // Space for voice) inserts it like spoken text. A Tab tap meanwhile is a
  // Tab press, sent on release; with no completion Tab is not held back.
  void UpdateCompletion(const mozc::commands::Output& output);
  void ClearCompletion();
  std::string completion_reading_;
  std::string completion_value_;
  uint64_t completion_seq_ = 0;
  std::unique_ptr<EventSourceTime> tab_timer_;
  std::unique_ptr<EventSourceTime> voice_timer_;
  // Output.redraw_after_ms: REFRESH_SUGGESTION when it is time.
  std::unique_ptr<EventSourceTime> redraw_timer_;
  std::string voice_partial_;
  // A recording's results are dropped once it is cancelled (focus out etc.).
  uint64_t voice_epoch_ = 0;
  // The key events that came while a recording was being recognized (T1,
  // zen/hold_keys.h): they wait for its text and then go as typed, so that
  // Enter commits the text shown with the microphone too (not what was
  // typed before it, the text left behind as a new composition) and keys
  // typed on come after it. Dropped with the recording.
  struct HeldKeyEvent {
    KeySym sym;
    uint32_t keycode;
    KeyStates state;
    bool layout_is_jp;
    bool is_key_up;
  };
  std::vector<HeldKeyEvent> keys_while_recognizing_;
  void ReplayKeysWhileRecognizing();
  // Callbacks check it on the event loop: the state may be gone by then.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::string aux_;  // error tooltip, or candidate window title.
  std::string url_;  // URL to be opened by a browser.
  std::string description_;
  std::string title_;
};

}  // namespace fcitx

#endif  // MOZC_UNIX_FCITX_FCITX_MOZC_H_
