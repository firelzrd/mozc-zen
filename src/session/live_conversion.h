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

// Live conversion's blocks in a session: the live editor
// (live/live_editor.h) with its driver (live/live_driver.h), and what joins
// them to the session: the keys (by the keymap), the composer edited at the
// caret, commits, and the output (preedit, candidates).

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "absl/time/time.h"
#include "live/live_driver.h"
#include "live/live_editor.h"
#include "protocol/commands.pb.h"
#include "session/ime_context.h"
#include "session/keymap.h"

namespace mozc {
namespace engine {
class EngineConverterInterface;
}  // namespace engine

namespace session {

class Session;

class LiveConversion {
 public:
  explicit LiveConversion(Session* session) : session_(session) {}

  // The editor is active: a block is selected, or composing goes on with
  // what the user fixed (or the caret inside).
  bool active() const;
  // Start it from what is shown (composing, or the whole-sentence
  // candidates): selecting the first (`direction` > 0) or the last block,
  // resizing all of it as one block, or composing with the caret before the
  // first character.
  bool EnterFocus(commands::Command* command, int direction);
  bool EnterResize(commands::Command* command, int direction);
  bool EnterAtStart(commands::Command* command);
  bool EnterAtEnd(commands::Command* command);
  // The first (`edge` < 0) or the last block selected (FocusFirstBlock /
  // FocusLastBlock).
  bool EnterFocusEdge(commands::Command* command, int edge);
  // A key the conversion keymap binds to a segment command, while composing
  // without the editor.
  bool FromComposing(commands::Command* command);
  // A key or command while active: true if handled (else the session's usual
  // handling follows, the editor ended if the text changes).
  bool HandleKey(commands::Command* command);
  bool HandleCommand(commands::Command* command);
  // After the session changed how the next characters are typed (it may
  // have fixed the last romaji): the output.
  void Refresh(commands::Command* command);
  // The output from the editor's view.
  void Show(commands::Command* command);

 private:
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

  ImeContext* context();
  const ImeContext* context() const;
  // Starts the editor with what is shown; false if there is nothing.
  bool Start();
  // Takes the predicted part of the prediction shown (Tab) into the
  // composer as typed.
  void TakeInPrediction(engine::EngineConverterInterface* converter);
  // A key by what it does composing and converting, in each state.
  bool HandleSelecting(commands::Command* command,
                       keymap::CompositionState::Commands composing,
                       keymap::ConversionState::Commands conversion);
  bool HandleComposing(commands::Command* command,
                       keymap::CompositionState::Commands composing,
                       keymap::ConversionState::Commands conversion);
  bool IsDeleting(const commands::KeyEvent& key) const;
  static std::optional<Script> ScriptOf(
      keymap::ConversionState::Commands command);
  // After an operation: its conversions, and the output; composing as usual
  // again if nothing needs the editor.
  void Finish(commands::Command* command);
  // Ends the editor, the composer's caret at the end; End(): also shows the
  // composition as usual.
  void Leave();
  void End(commands::Command* command);
  // After Leave(), for a key that goes on from the suggestion. False.
  bool Reshow(commands::Command* command);
  // The characters at the end of the composition that are romaji still being
  // typed.
  size_t Pending() const;
  // The editor's reading from the composer, if it changed at the caret.
  void Sync();
  // The edit `edit` at the caret through the composer, then the editor; it
  // returns whether it changed what is after the caret.
  template <typename EditFn>
  void EditAtCaret(commands::Command* command, EditFn edit);
  void Type(commands::Command* command);
  // A voice result put at the end.
  bool InsertSpokenText(commands::Command* command);
  // Commits finished sentences of a long input, as
  // Session::MaybeAutoCommitLive.
  void AutoCommit(commands::Command* command);
  // Commits all that is shown (`all`: LiveEditor::CommitAll) or up to the
  // selected block (LiveEditor::Commit).
  void Commit(commands::Command* command, bool all);
  // What was committed: learned, taken from the composer, the context of
  // what follows.
  void TakeCommitted(const live::LiveEditor::Committed& committed);
  static commands::Result ResultOf(
      const live::LiveEditor::Committed& committed);
  // Commits all that is shown (whatever the Enter setting), then `then`; the
  // results of both.
  void CommitAnd(commands::Command* command,
                 const std::function<void()>& then);
  // A key typed while the menu is open starts the next text.
  void CommitAndType(commands::Command* command);
  void Transliterate(commands::Command* command, Script script);
  // The candidate window's shortcut of `key` (1-9), or 0.
  int Shortcut(const commands::KeyEvent& key) const;
  // The rules; when one is broken, the editor ends (composing again).
  bool Checked(commands::Command* command);
  // A block was resized: it and the one after it are shown in kana until
  // the keys pause (kResizeKanaTime).
  void Resized();

  // How long a resized block stays in kana after the last key.
  static constexpr absl::Duration kResizeKanaTime = absl::Milliseconds(400);

  Session* session_;
  std::unique_ptr<live::LiveEditor> editor_;
  std::unique_ptr<live::LiveDriver> driver_;
  // Until when the block resized is shown in kana (none: as converted).
  std::optional<absl::Time> kana_until_;
};

}  // namespace session
}  // namespace mozc

#endif  // MOZC_SESSION_LIVE_CONVERSION_H_
