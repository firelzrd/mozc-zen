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


#ifndef MOZC_SESSION_LIVE_CONVERSION_H_
#define MOZC_SESSION_LIVE_CONVERSION_H_

// Live conversion's cut and blocks in a session: the live editor
// (live/live_editor.h) with its driver (live/live_driver.h), and what joins
// them to the session: the keys (by the conversion keymap), the composer
// edited at the cut, commits, and the output (preedit, candidates, the cut
// guide).

#include <memory>
#include <string>

#include "live/live_driver.h"
#include "live/live_editor.h"
#include "protocol/commands.pb.h"
#include "session/ime_context.h"

namespace mozc {
namespace engine {
class EngineConverterInterface;
}  // namespace engine

namespace session {

class Session;

class LiveConversion {
 public:
  explicit LiveConversion(Session* session) : session_(session) {}

  // The editor is active (from placing the cut on until it ends).
  bool active() const;
  // Starts it from what is shown (composing, or the whole-sentence
  // candidates): cutting (`cut`; from the end for `direction` < 0, else
  // before the first character, or at the end for `edge`) or moving between
  // the phrases (from the last for `direction` < 0, else the first).
  bool Enter(commands::Command* command, bool cut, int direction,
             bool edge = false);
  // A key the conversion keymap binds to a segment command, while
  // composing: starts the cut or moving between the phrases shown.
  bool FromComposing(commands::Command* command);
  // A key or command while active: true if handled (else the editor has
  // ended and the session's usual handling follows).
  bool HandleKey(commands::Command* command);
  bool HandleCommand(commands::Command* command);

 private:
  ImeContext* context();
  const ImeContext* context() const;
  // Takes the predicted part of the prediction shown (Tab) into the
  // composer as typed.
  void TakeInPrediction(engine::EngineConverterInterface* converter);
  // Ends it: back to composing with what is left, shown as usual.
  void End(commands::Command* command);
  // The output from the editor's view.
  void Show(commands::Command* command);
  // The edit `edit` at the cut through the composer, then the editor.
  template <typename EditFn>
  void EditAtCut(commands::Command* command, EditFn edit);
  // Commits all that is shown (`all`: LiveEditor::CommitAll) or up to the
  // focused block (LiveEditor::Commit).
  void Commit(commands::Command* command, bool all);
  // A key typed while choosing: commits all that is shown (whatever the
  // Enter setting), then the key starts the next text.
  void CommitAndType(commands::Command* command);
  // F6-F10 and their relatives (live_editor.md §6): the block they are at
  // shown as the script, from the keys typed for it (the composer's
  // transliterations); repeated, the key goes on to the next one it has (the
  // cases of the alphanumerics, the kana types).
  enum class Script {
    kHiragana,
    kFullKatakana,
    kHalfKatakana,
    kHalfWidth,  // half-width katakana, or alphanumerics where there is no kana
    kFullAscii,
    kHalfAscii,
    kSwitchKana,  // hiragana, full katakana, half katakana, ...
  };
  void Transliterate(commands::Command* command, Script script);
  // The candidate window's shortcut of `key` (1-9), or 0.
  int Shortcut(const commands::KeyEvent& key) const;
  // The rules; when one is broken, the editor ends (composing again).
  bool Checked(commands::Command* command);
  // How to leave the cut, shown while it is placed.
  std::string Guide() const;

  Session* session_;
  std::unique_ptr<live::LiveEditor> editor_;
  std::unique_ptr<live::LiveDriver> driver_;
};

}  // namespace session
}  // namespace mozc

#endif  // MOZC_SESSION_LIVE_CONVERSION_H_
