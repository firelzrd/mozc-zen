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


#include "session/live_conversion.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/clock.h"
#include "base/util.h"
#include "composer/composer.h"
#include "composer/key_event_util.h"
#include "engine/commit_record.h"
#include "engine/engine_converter_interface.h"
#include "live/live_driver.h"
#include "live/live_editor.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/ime_context.h"
#include "session/keymap.h"
#include "session/session.h"
#include "transliteration/transliteration.h"

namespace mozc {
namespace session {

using ::mozc::engine::EngineConverterInterface;

ImeContext* LiveConversion::context() { return session_->context_.get(); }
const ImeContext* LiveConversion::context() const {
  return session_->context_.get();
}

namespace {

using CompositionCommand = keymap::CompositionState::Commands;
using ConversionCommand = keymap::ConversionState::Commands;

// -1 (left), +1 (right), or 0 for another command.
int FocusDirection(const ConversionCommand command) {
  switch (command) {
    case keymap::ConversionState::SEGMENT_FOCUS_LEFT:
    case keymap::ConversionState::MOVE_BLOCK_LEFT:
      return -1;
    case keymap::ConversionState::SEGMENT_FOCUS_RIGHT:
    case keymap::ConversionState::MOVE_BLOCK_RIGHT:
      return +1;
    default:
      return 0;
  }
}

int ResizeDirection(const ConversionCommand command) {
  switch (command) {
    case keymap::ConversionState::SEGMENT_WIDTH_SHRINK:
    case keymap::ConversionState::MOVE_CUT_LEFT:
      return -1;
    case keymap::ConversionState::SEGMENT_WIDTH_EXPAND:
    case keymap::ConversionState::MOVE_CUT_RIGHT:
      return +1;
    default:
      return 0;
  }
}

// -1 (the first block), +1 (the last), or 0 for another command.
int FocusEdge(const ConversionCommand command) {
  switch (command) {
    case keymap::ConversionState::FOCUS_FIRST_BLOCK:
      return -1;
    case keymap::ConversionState::FOCUS_LAST_BLOCK:
      return +1;
    default:
      return 0;
  }
}

// Composing, Up and Down resize as Shift+Right and Left do (selecting, they
// choose when the menu is open).
int ComposingResizeDirection(const ConversionCommand command) {
  switch (command) {
    case keymap::ConversionState::MENU_NEXT_OR_SHRINK:
      return -1;
    case keymap::ConversionState::MENU_PREV_OR_EXPAND:
      return +1;
    default:
      return ResizeDirection(command);
  }
}

}  // namespace

std::optional<LiveConversion::Script> LiveConversion::ScriptOf(
    const ConversionCommand command) {
  switch (command) {
    case keymap::ConversionState::CONVERT_TO_HIRAGANA:
    case keymap::ConversionState::DISPLAY_AS_HIRAGANA:
      return Script::kHiragana;
    case keymap::ConversionState::CONVERT_TO_FULL_KATAKANA:
    case keymap::ConversionState::DISPLAY_AS_FULL_KATAKANA:
      return Script::kFullKatakana;
    case keymap::ConversionState::CONVERT_TO_HALF_KATAKANA:
    case keymap::ConversionState::DISPLAY_AS_HALF_KATAKANA:
      return Script::kHalfKatakana;
    case keymap::ConversionState::CONVERT_TO_HALF_WIDTH:
    case keymap::ConversionState::TRANSLATE_HALF_WIDTH:
      return Script::kHalfWidth;
    case keymap::ConversionState::CONVERT_TO_FULL_ALPHANUMERIC:
    case keymap::ConversionState::TRANSLATE_FULL_ASCII:
      return Script::kFullAscii;
    case keymap::ConversionState::CONVERT_TO_HALF_ALPHANUMERIC:
    case keymap::ConversionState::TRANSLATE_HALF_ASCII:
      return Script::kHalfAscii;
    case keymap::ConversionState::SWITCH_KANA_TYPE:
      return Script::kSwitchKana;
    default:
      return std::nullopt;
  }
}

// The live editor.

bool LiveConversion::active() const {
  return editor_ != nullptr && editor_->active();
}

bool LiveConversion::Start() {
  if (!session_->IsLiveConversion() || context()->composer().Empty() ||
      !(context()->state() &
        (ImeContext::COMPOSITION | ImeContext::CONVERSION))) {
    return false;
  }
  EngineConverterInterface* converter = context()->mutable_converter();
  converter->SetLiveContext(context()->client_context());
  // Predicting (Tab): the live editor starts from the prediction shown, as
  // if its whole reading had been typed: the predicted part joins the
  // composer (it stays there when composing goes on, as typed text does).
  if (context()->state() == ImeContext::CONVERSION) {
    TakeInPrediction(converter);
  }
  // What is shown (the live suggestion, or the whole-sentence candidate
  // chosen with Space, or the prediction chosen with Tab), before leaving
  // the conversion.
  std::vector<live::Span> shown = converter->GetLiveSpans(context()->composer());
  // What was shown before the user changed it (a candidate chosen with
  // Space since), for what the commits teach zenz.
  std::vector<live::Span> original =
      converter->GetLiveShownFirst(context()->composer());
  if (context()->state() == ImeContext::CONVERSION) {
    converter->Cancel();
    session_->SetState(ImeContext::COMPOSITION);
  }
  if (editor_ == nullptr) {
    editor_ = std::make_unique<live::LiveEditor>();
    driver_ = std::make_unique<live::LiveDriver>(
        editor_.get(), converter->GetLiveProvider());
  }
  driver_->Reset();  // nothing from before
  kana_until_.reset();
  editor_->Start(std::move(shown), context()->client_context().preceding_text(),
                 std::move(original));
  return editor_->active();
}

void LiveConversion::TakeInPrediction(EngineConverterInterface* converter) {
  // As typed, also over a pending romaji (the composer's table decides).
  const std::string key = converter->GetPredictionReading();
  if (!key.empty()) context()->mutable_composer()->TakeInReading(key);
}

bool LiveConversion::EnterFocus(commands::Command* command,
                                const int direction) {
  if (!Start()) return false;
  editor_->MoveFocus(direction, command->input().key().is_auto_repeat());
  Finish(command);
  return true;
}

bool LiveConversion::EnterResize(commands::Command* command,
                                 const int direction) {
  if (!Start()) return false;
  editor_->Resize(direction, command->input().key().is_auto_repeat(),
                  /*whole=*/true);
  Resized();
  Finish(command);
  return true;
}

bool LiveConversion::EnterAtStart(commands::Command* command) {
  if (!Start()) return false;
  editor_->CaretToStart();
  Finish(command);
  return true;
}

bool LiveConversion::EnterFocusEdge(commands::Command* command,
                                    const int edge) {
  if (!Start()) return false;
  edge < 0 ? editor_->FocusFirst() : editor_->FocusLast();
  Finish(command);
  return true;
}

bool LiveConversion::EnterAtEnd(commands::Command* command) {
  if (!Start()) return false;
  editor_->ComposeAtEnd();
  Finish(command);
  return true;
}

bool LiveConversion::FromComposing(commands::Command* command) {
  // Under live conversion what is composed is shown converted: a key does
  // what the conversion keymap binds it to (moving between the segments
  // moves between the phrases shown, resizing resizes), in every keymap
  // style.
  if (!session_->IsLiveConversion() ||
      context()->state() != ImeContext::COMPOSITION ||
      context()->composer().Empty()) {
    return false;
  }
  ConversionCommand conversion = keymap::ConversionState::NONE;
  if (!context()->GetKeyMapManager().GetCommandConversion(
          command->input().key(), &conversion)) {
    return false;
  }
  if (const int direction = FocusDirection(conversion); direction != 0) {
    return EnterFocus(command, direction);
  }
  if (const int direction = ComposingResizeDirection(conversion);
      direction != 0) {
    return EnterResize(command, direction);
  }
  if (const int edge = FocusEdge(conversion); edge != 0) {
    return EnterFocusEdge(command, edge);
  }
  // With no block selected, as without Shift.
  if (conversion == keymap::ConversionState::BLOCK_BACKSPACE) {
    return session_->Backspace(command);
  }
  if (conversion == keymap::ConversionState::BLOCK_DELETE) {
    return session_->Delete(command);
  }
  return false;
}

bool LiveConversion::IsDeleting(const commands::KeyEvent& key) const {
  CompositionCommand composing = keymap::CompositionState::NONE;
  return context()->GetKeyMapManager().GetCommandComposition(key,
                                                             &composing) &&
         (composing == keymap::CompositionState::BACKSPACE ||
          composing == keymap::CompositionState::DEL);
}

bool LiveConversion::Checked(commands::Command* command) {
  const std::string broken = editor_->CheckInvariants(
      context()->composer().GetStringForPreedit());
  if (broken.empty()) return true;
  // Never stuck in a broken state: composing again with the reading.
  LOG(DFATAL) << "live editor: " << broken;
  End(command);
  return false;
}

void LiveConversion::Finish(commands::Command* command) {
  driver_->Run(command->input().key().is_auto_repeat());
  command->mutable_output()->set_consumed(true);
  if (editor_->state() != live::State::kSelecting &&
      !editor_->NeededForComposing()) {
    End(command);  // composing as usual
    return;
  }
  if (Checked(command)) Show(command);
}

void LiveConversion::Refresh(commands::Command* command) {
  Sync();
  Finish(command);
}

void LiveConversion::Resized() {
  // Read here, so a change applies at once.
  const int32_t ms = std::clamp<int32_t>(
      context()->GetConfig().zen_config().resize_kana_ms(), 0, 2000);
  if (ms == 0) {
    kana_until_.reset();
    return;
  }
  kana_until_ = Clock::GetAbslTime() + absl::Milliseconds(ms);
}

void LiveConversion::Leave() {
  kana_until_.reset();
  editor_->Cancel();
  driver_->Reset();
  context()->mutable_composer()->MoveCursorToEnd();
}

void LiveConversion::End(commands::Command* command) {
  Leave();
  command->mutable_output()->set_consumed(true);
  if (context()->composer().Empty()) {
    session_->ToPrecomposition();
    session_->Output(command);
    return;
  }
  session_->SetState(ImeContext::COMPOSITION);
  if (session_->Suggest(command->input())) {
    session_->Output(command);
  } else {
    session_->OutputComposition(command);
  }
}

size_t LiveConversion::Pending() const {
  // The prediction query drops the romaji still being typed at the end.
  const composer::Composer& composer = context()->composer();
  const size_t all = Util::CharsLen(composer.GetStringForPreedit());
  const size_t query = Util::CharsLen(composer.GetQueryForPrediction());
  return all > query ? all - query : 0;
}

void LiveConversion::Sync() {
  const std::string reading = context()->composer().GetStringForPreedit();
  if (reading == editor_->Reading()) return;
  editor_->Return();
  // What is after the caret did not change.
  const size_t old_length = Util::CharsLen(editor_->Reading());
  const size_t after = old_length - editor_->CaretPosition();
  const size_t length = Util::CharsLen(reading);
  editor_->SetReading(reading, length > after ? length - after : 0,
                      editor_->caret_inside() ? 0 : Pending());
}

template <typename EditFn>
void LiveConversion::EditAtCaret(commands::Command* command, EditFn edit) {
  composer::Composer* composer = context()->mutable_composer();
  const size_t old_length = Util::CharsLen(editor_->Reading());
  const size_t caret = editor_->CaretPosition();
  const bool inside = editor_->caret_inside();
  if (inside) {
    composer->MoveCursorTo(caret);
  } else {
    composer->MoveCursorToEnd();
  }
  const bool forward = edit(composer);
  session_->ClearUndoContext();
  const std::string reading = composer->GetStringForPreedit();
  const size_t length = Util::CharsLen(reading);
  // What is after the caret stays; but a deletion after it.
  const size_t after = old_length - caret;
  const size_t now = forward ? caret : (length > after ? length - after : 0);
  editor_->SetReading(reading, now, inside ? 0 : Pending());
  Finish(command);
}

void LiveConversion::Type(commands::Command* command) {
  EditAtCaret(command, [&](composer::Composer* c) {
    c->InsertCharacterKeyEvent(command->input().key());
    return false;
  });
  if (active()) AutoCommit(command);
}

void LiveConversion::AutoCommit(commands::Command* command) {
  if (editor_->state() != live::State::kComposing || editor_->caret_inside() ||
      command->output().has_result()) {
    return;
  }
  // The first blocks that make up `chars` characters of the reading (with
  // `at_least`, the fewest that make up as many).
  size_t count = 0;
  auto prefix = [&](const size_t chars, const bool at_least, std::string* key,
                    std::string* value) {
    key->clear();
    value->clear();
    size_t length = 0;
    const std::vector<live::Span>& blocks = editor_->blocks();
    for (size_t i = 0; i + 1 < blocks.size(); ++i) {
      key->append(blocks[i].reading);
      value->append(blocks[i].display);
      length += Util::CharsLen(blocks[i].reading);
      if (length < chars) continue;
      count = i + 1;
      return length == chars || at_least;
    }
    return false;
  };
  std::string key, value;
  if (!session_->FindAutoCommit(prefix, &key, &value)) return;
  const live::LiveEditor::Committed committed = editor_->CommitFirst(count);
  if (committed.text.empty()) return;
  TakeCommitted(committed);
  context()->mutable_composer()->MoveCursorToEnd();
  const commands::Result result = ResultOf(committed);
  command->clear_output();
  Finish(command);
  *command->mutable_output()->mutable_result() = result;
}

namespace {

// The commit of the live editor's blocks (zenz_learning.md §2): the blocks
// the user fixed are compared with what was shown before.
engine::CommitRecord RecordOf(const live::LiveEditor::Committed& committed) {
  engine::CommitRecord record;
  record.source = engine::CommitRecord::Source::kLiveEditor;
  for (const live::Span& span : committed.original) {
    record.shown.push_back(
        {span.reading, span.display, span.writer, span.applied});
  }
  record.shown_offset = committed.original_offset;
  for (const live::Span& block : committed.blocks) {
    record.committed.push_back({block.reading, block.display,
                                block.origin == live::Origin::kUser});
  }
  record.following = committed.following;
  return record;
}

}  // namespace

commands::Result LiveConversion::ResultOf(
    const live::LiveEditor::Committed& committed) {
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value(committed.text);
  result.set_key(committed.text);
  return result;
}

void LiveConversion::TakeCommitted(
    const live::LiveEditor::Committed& committed) {
  // Learned as Space's conversions are (Mozc's learning and zenz's), after
  // what was committed before.
  context()->mutable_converter()->CommitLiveBlocks(
      context()->composer(), context()->client_context(), RecordOf(committed));
  context()->mutable_composer()->DeleteRange(0, committed.reading_chars);
  // The committed text is the context of what follows.
  commands::Context* client = context()->mutable_client_context();
  client->set_preceding_text(client->preceding_text() + committed.text);
}

void LiveConversion::Commit(commands::Command* command, const bool all) {
  const live::LiveEditor::Committed committed =
      all ? editor_->CommitAll() : editor_->Commit();
  command->mutable_output()->set_consumed(true);
  if (!committed.text.empty()) TakeCommitted(committed);
  if (!editor_->active()) {
    // Everything committed.
    driver_->Reset();
    const commands::Context client = context()->client_context();
    context()->mutable_composer()->Reset();
    session_->ToPrecomposition();
    *context()->mutable_client_context() = client;
    session_->Output(command);
  } else {
    context()->mutable_composer()->MoveCursorToEnd();
    Finish(command);
  }
  if (!committed.text.empty()) {
    *command->mutable_output()->mutable_result() = ResultOf(committed);
  }
}

int LiveConversion::Shortcut(const commands::KeyEvent& key) const {
  // As Session::MaybeSelectCandidate: not from a virtual keyboard, CapsLock
  // aside.
  if (context()->GetRequest().special_romanji_table() !=
      commands::Request::DEFAULT_TABLE) {
    return 0;
  }
  commands::KeyEvent normalized;
  KeyEventUtil::NormalizeModifiers(key, &normalized);
  if (normalized.modifier_keys_size() > 0 || normalized.has_special_key() ||
      !normalized.has_key_code()) {
    return 0;
  }
  const uint32_t code = normalized.key_code();
  return code >= '1' && code <= '9' ? static_cast<int>(code - '0') : 0;
}

void LiveConversion::CommitAnd(commands::Command* command,
                               const std::function<void()>& then) {
  // All that is shown, as Enter's commit of all whatever the user's Enter
  // setting (learned once, here)...
  Commit(command, /*all=*/true);
  commands::Output* output = command->mutable_output();
  commands::Result committed = std::move(*output->mutable_result());
  command->clear_output();
  // ... then the key, as after it. The context kept is the one with the
  // committed text.
  then();
  output->set_consumed(true);
  if (committed.value().empty()) return;
  if (output->has_result()) {
    // The key committed at once too: after the text.
    committed.set_value(committed.value() + output->result().value());
    committed.set_key(committed.key() + output->result().key());
  }
  *output->mutable_result() = std::move(committed);
}

void LiveConversion::CommitAndType(commands::Command* command) {
  // The key is the first of the next text, as Mozc's conversion does
  // (Session::InsertCharacter in the conversion state).
  CommitAnd(command, [&] {
    const commands::KeyEvent& key = command->input().key();
    if (key.input_style() == commands::KeyEvent::DIRECT_INPUT) {
      context()->mutable_composer()->InsertCharacterKeyEvent(key);
      session_->CommitCompositionDirectly(command);
    } else {
      session_->InsertCharacter(command);
    }
  });
}

namespace {

// The strings a transliteration key goes through for the span [pos, pos +
// size) of the composition, as the composer has them (what was typed for it),
// without repeats (the as-typed case that is also the lower one is one).
std::vector<std::string> TransliterationCycle(
    const composer::Composer& composer, const size_t pos, const size_t size,
    const std::vector<transliteration::TransliterationType>& types) {
  std::vector<std::string> cycle;
  for (const transliteration::TransliterationType type : types) {
    std::string text = composer.GetSubTransliteration(type, pos, size);
    if (text.empty() || std::find(cycle.begin(), cycle.end(), text) !=
                            cycle.end()) {
      continue;
    }
    cycle.push_back(std::move(text));
  }
  return cycle;
}

}  // namespace

void LiveConversion::Transliterate(commands::Command* command,
                                   const Script script) {
  const std::optional<size_t> target = editor_->TransliterationTarget();
  if (target.has_value()) {
    const std::vector<live::Span>& blocks = editor_->blocks();
    size_t pos = 0;
    for (size_t i = 0; i < *target; ++i) {
      pos += Util::CharsLen(blocks[i].reading);
    }
    const size_t size = Util::CharsLen(blocks[*target].reading);
    const std::string& shown = blocks[*target].display;
    using transliteration::TransliterationType;
    std::vector<TransliterationType> types;
    Script effective = script;
    if (script == Script::kHalfWidth) {
      // As the conversion does: by what is shown.
      const bool kana = Util::ContainsScriptType(shown, Util::KATAKANA) ||
                        Util::ContainsScriptType(shown, Util::HIRAGANA) ||
                        Util::ContainsScriptType(shown, Util::KANJI) ||
                        Util::IsKanaSymbolContained(shown);
      effective = kana ? Script::kHalfKatakana : Script::kHalfAscii;
    }
    switch (effective) {
      case Script::kHiragana:
        types = {transliteration::HIRAGANA};
        break;
      case Script::kFullKatakana:
        types = {transliteration::FULL_KATAKANA};
        break;
      case Script::kHalfKatakana:
        types = {transliteration::HALF_KATAKANA};
        break;
      case Script::kFullAscii:
        types = {transliteration::FULL_ASCII, transliteration::FULL_ASCII_UPPER,
                 transliteration::FULL_ASCII_LOWER,
                 transliteration::FULL_ASCII_CAPITALIZED};
        break;
      case Script::kHalfAscii:
        types = {transliteration::HALF_ASCII, transliteration::HALF_ASCII_UPPER,
                 transliteration::HALF_ASCII_LOWER,
                 transliteration::HALF_ASCII_CAPITALIZED};
        break;
      case Script::kSwitchKana:
        types = {transliteration::HIRAGANA, transliteration::FULL_KATAKANA,
                 transliteration::HALF_KATAKANA};
        break;
      case Script::kHalfWidth:
        break;  // decided above
    }
    const std::vector<std::string> cycle =
        TransliterationCycle(context()->composer(), pos, size, types);
    if (!cycle.empty()) {
      // The next one after what is shown; the first if it is none of them.
      const auto it = std::find(cycle.begin(), cycle.end(), shown);
      const std::string& next =
          it == cycle.end() || it + 1 == cycle.end() ? cycle.front() : *(it + 1);
      editor_->ShowTargetAs(next);
    }
  }
  Finish(command);
}

namespace {

// The keys that change how the next characters are typed, not the text.
bool IsModeCommand(const keymap::CompositionState::Commands command) {
  switch (command) {
    case keymap::CompositionState::IME_ON:
    case keymap::CompositionState::TOGGLE_ALPHANUMERIC_MODE:
    case keymap::CompositionState::COMPOSITION_MODE_HIRAGANA:
    case keymap::CompositionState::COMPOSITION_MODE_FULL_KATAKANA:
    case keymap::CompositionState::COMPOSITION_MODE_HALF_KATAKANA:
    case keymap::CompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC:
    case keymap::CompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC:
      return true;
    default:
      return false;
  }
}

}  // namespace

bool LiveConversion::HandleKey(commands::Command* command) {
  if (context()->state() != ImeContext::COMPOSITION ||
      context()->composer().Empty()) {
    editor_->Cancel();  // left behind by another path
    return false;
  }
  context()->mutable_converter()->SetLiveContext(context()->client_context());
  // Any key ends the kana of a block resized (a resize starts it again).
  kana_until_.reset();
  const commands::KeyEvent& key = command->input().key();
  const keymap::KeyMapManager& keymap = context()->GetKeyMapManager();
  // What the key does composing, and converting.
  CompositionCommand composing = keymap::CompositionState::NONE;
  if (!keymap.GetCommandComposition(key, &composing)) {
    composing = keymap::CompositionState::NONE;
  }
  ConversionCommand conversion = keymap::ConversionState::NONE;
  if (!keymap.GetCommandConversion(key, &conversion)) {
    conversion = keymap::ConversionState::NONE;
  }
  if (IsModeCommand(composing)) {
    return session_->SendKeyCompositionState(command);  // shows Refresh()
  }
  if (composing == keymap::CompositionState::IME_OFF) {
    CommitAnd(command, [&] { session_->IMEOff(command); });
    return true;
  }
  if (const int direction = FocusDirection(conversion); direction != 0) {
    editor_->MoveFocus(direction, key.is_auto_repeat());
    Finish(command);
    return true;
  }
  if (const int edge = FocusEdge(conversion); edge != 0) {
    edge < 0 ? editor_->FocusFirst() : editor_->FocusLast();
    Finish(command);
    return true;
  }
  if (const int direction =
          editor_->state() == live::State::kSelecting
              ? ResizeDirection(conversion)
              : ComposingResizeDirection(conversion);
      direction != 0) {
    editor_->Resize(direction, key.is_auto_repeat());
    Resized();
    Finish(command);
    return true;
  }
  return editor_->state() == live::State::kSelecting
             ? HandleSelecting(command, composing, conversion)
             : HandleComposing(command, composing, conversion);
}

bool LiveConversion::HandleSelecting(commands::Command* command,
                                     const CompositionCommand composing,
                                     const ConversionCommand conversion) {
  const commands::KeyEvent& key = command->input().key();
  // The candidate window's shortcuts (1-9 on the page shown) choose; one
  // without a candidate is typed, as below.
  if (editor_->menu_open()) {
    if (const int shortcut = Shortcut(key); shortcut > 0) {
      const int page = editor_->GetView().candidate / 9 * 9;
      if (editor_->Choose(page + shortcut - 1)) {
        Finish(command);
        return true;
      }
    }
  }
  const bool edge_backspace =
      conversion == keymap::ConversionState::BLOCK_BACKSPACE;
  if (edge_backspace || conversion == keymap::ConversionState::BLOCK_DELETE) {
    editor_->OpenAtEdge();
    EditAtCaret(command, [&](composer::Composer* c) {
      edge_backspace ? c->Backspace() : c->Delete();
      return !edge_backspace;
    });
    return true;
  }
  if (IsDeleting(key)) {
    // Back to composing, nothing deleted; held, it goes on deleting there.
    editor_->Return();
    context()->mutable_composer()->MoveCursorToEnd();
    Finish(command);
    return true;
  }
  switch (conversion) {
    case keymap::ConversionState::INSERT_CHARACTER:
      if (editor_->menu_open()) {
        CommitAndType(command);
        return true;
      }
      if (!editor_->HasFixed()) {
        Leave();
        return false;  // composing as usual
      }
      editor_->ComposeAtEnd();
      Type(command);
      return true;
    // Home and End: composing at the start or at the end, as they put the
    // caret while composing; the candidate chosen is kept.
    case keymap::ConversionState::SEGMENT_FOCUS_FIRST:
      editor_->CaretToStart();
      break;
    case keymap::ConversionState::SEGMENT_FOCUS_LAST:
      editor_->ComposeAtEnd();
      break;
    case keymap::ConversionState::MENU_NEXT_OR_SHRINK:
      if (editor_->menu_open()) {
        editor_->Convert(+1);
      } else {
        editor_->Resize(-1, key.is_auto_repeat());
        Resized();
      }
      break;
    case keymap::ConversionState::MENU_PREV_OR_EXPAND:
      if (editor_->menu_open()) {
        editor_->Convert(-1);
      } else {
        editor_->Resize(+1, key.is_auto_repeat());
        Resized();
      }
      break;
    case keymap::ConversionState::CONVERT_NEXT:
    case keymap::ConversionState::CONVERT_NEXT_PAGE:
    case keymap::ConversionState::PREDICT_AND_CONVERT:
      editor_->Convert(+1);
      break;
    case keymap::ConversionState::CONVERT_PREV:
    case keymap::ConversionState::CONVERT_PREV_PAGE:
      editor_->Convert(-1);
      break;
    case keymap::ConversionState::COMMIT:
      // Enter: all that is shown, or up to the block (the rest as shown,
      // the next Enter commits it) by the user's setting; read here, so a
      // change applies at once.
      Commit(command, /*all=*/!context()
                          ->GetConfig()
                          .zen_config()
                          .enter_commits_to_block());
      return true;
    case keymap::ConversionState::COMMIT_SEGMENT:
      Commit(command, /*all=*/false);
      return true;
    case keymap::ConversionState::CANCEL:
    case keymap::ConversionState::CANCEL_AND_IME_OFF:
      End(command);
      return true;
    case keymap::ConversionState::NONE:
      break;
    default:
      if (const std::optional<Script> script = ScriptOf(conversion)) {
        Transliterate(command, *script);
        return true;
      }
      // Anything else: as composing again (e.g. CommitReading).
      Leave();
      return false;
  }
  Finish(command);
  return true;
}

bool LiveConversion::HandleComposing(commands::Command* command,
                                     const CompositionCommand composing,
                                     const ConversionCommand conversion) {
  const commands::KeyEvent& key = command->input().key();
  const bool inside = editor_->caret_inside();
  const bool repeat = key.is_auto_repeat();
  // Held only to stay as shown: an edit is the session's again.
  const bool plain = !inside && !editor_->HasFixed();
  CompositionCommand action = composing;
  if (conversion == keymap::ConversionState::BLOCK_BACKSPACE) {
    action = keymap::CompositionState::BACKSPACE;
  } else if (conversion == keymap::ConversionState::BLOCK_DELETE) {
    action = keymap::CompositionState::DEL;
  }
  switch (action) {
    case keymap::CompositionState::BACKSPACE:
    case keymap::CompositionState::DEL: {
      if (plain) {
        Leave();
        return false;
      }
      const bool backspace = action == keymap::CompositionState::BACKSPACE;
      const size_t caret = editor_->CaretPosition();
      const std::vector<live::Span>& blocks = editor_->blocks();
      // Held, the block's own key (Shift+Backspace) stops where the block has
      // nothing left before the caret; nothing is before the first character.
      size_t open = 0;
      while (open < blocks.size() && !blocks[open].reading.empty()) ++open;
      if (backspace &&
          (caret == 0 ||
           (conversion == keymap::ConversionState::BLOCK_BACKSPACE && inside &&
            repeat && open < blocks.size()))) {
        break;
      }
      EditAtCaret(command, [&](composer::Composer* c) {
        backspace ? c->Backspace() : c->Delete();
        return !backspace;
      });
      return true;
    }
    case keymap::CompositionState::INSERT_CHARACTER:
      if (plain) {
        Leave();
        return false;
      }
      Type(command);
      return true;
    case keymap::CompositionState::MOVE_CURSOR_LEFT:
    case keymap::CompositionState::MOVE_CUT_LEFT:
      editor_->Resize(-1, repeat);
      Resized();
      break;
    case keymap::CompositionState::MOVE_CURSOR_RIGHT:
    case keymap::CompositionState::MOVE_CUT_RIGHT:
      editor_->Resize(+1, repeat);
      Resized();
      break;
    case keymap::CompositionState::MOVE_BLOCK_LEFT:
      editor_->MoveFocus(-1, repeat);
      break;
    case keymap::CompositionState::MOVE_BLOCK_RIGHT:
      editor_->MoveFocus(+1, repeat);
      break;
    case keymap::CompositionState::MOVE_CURSOR_TO_BEGINNING:
      editor_->CaretToStart();
      break;
    case keymap::CompositionState::MOVE_MOVE_CURSOR_TO_END:
      editor_->CaretToEnd();
      break;
    case keymap::CompositionState::CONVERT:
    case keymap::CompositionState::CONVERT_WITHOUT_HISTORY:
    case keymap::CompositionState::PREDICT_AND_CONVERT:
      if (plain) {
        Leave();
        return Reshow(command);
      }
      editor_->Convert(+1);
      break;
    case keymap::CompositionState::COMMIT:
    case keymap::CompositionState::COMMIT_FIRST_SUGGESTION:
      Commit(command, /*all=*/true);
      return true;
    case keymap::CompositionState::CANCEL:
      if (plain) {
        Leave();
        return false;
      }
      End(command);
      return true;
    case keymap::CompositionState::NONE:
      break;
    default:
      if (inside) {
        if (const std::optional<Script> script = ScriptOf(conversion)) {
          Transliterate(command, *script);
          return true;
        }
      }
      Leave();
      return Reshow(command);
  }
  Finish(command);
  return true;
}

bool LiveConversion::Reshow(commands::Command* command) {
  // The session goes on from a suggestion of the whole composition.
  session_->Suggest(command->input());
  return false;
}

bool LiveConversion::InsertSpokenText(commands::Command* command) {
  if (editor_->menu_open()) {
    CommitAnd(command, [&] { session_->InsertSpokenText(command); });
    return true;
  }
  if (!editor_->HasFixed()) {
    Leave();
    return false;
  }
  if (!session_->AddSpokenText(command)) {
    session_->DoNothing(command);
    Show(command);
    return true;
  }
  // The blocks of what was put at the end, as the composer has them.
  const size_t before = Util::CharsLen(editor_->Reading());
  std::vector<live::Span> spans =
      context()->converter().GetSpokenSpans(context()->composer(), before);
  std::string reading = editor_->Reading();
  for (const live::Span& span : spans) reading += span.reading;
  if (reading == context()->composer().GetStringForPreedit()) {
    editor_->Append(std::move(spans));
  } else {
    Sync();
  }
  Finish(command);
  if (active()) AutoCommit(command);
  return true;
}

bool LiveConversion::HandleCommand(commands::Command* command) {
  if (context()->state() != ImeContext::COMPOSITION ||
      context()->composer().Empty()) {
    editor_->Cancel();
    return false;
  }
  context()->mutable_converter()->SetLiveContext(context()->client_context());
  switch (command->input().command().type()) {
    case commands::SessionCommand::REFRESH_SUGGESTION:
      // The display is sent either way (the frontend redraws from it); the
      // kana of a block resized end once the keys have paused long enough.
      if (kana_until_.has_value() && Clock::GetAbslTime() >= *kana_until_) {
        kana_until_.reset();
      }
      command->mutable_output()->set_consumed(true);
      driver_->OnBackgroundUpdate();
      if (Checked(command)) Show(command);
      return true;
    case commands::SessionCommand::SUBMIT:
      kana_until_.reset();
      Commit(command, /*all=*/true);
      return true;
    case commands::SessionCommand::INSERT_SPOKEN_TEXT:
      kana_until_.reset();
      return InsertSpokenText(command);
    case commands::SessionCommand::SWITCH_COMPOSITION_MODE:
    case commands::SessionCommand::GET_STATUS:
    case commands::SessionCommand::SHOW_VOICE_OVERLAY:
    case commands::SessionCommand::HIDE_VOICE_OVERLAY:
    case commands::SessionCommand::SHOW_PEEK:
    case commands::SessionCommand::HIDE_PEEK:
      // Nothing of the text changes: the session does it, and shows what is
      // here (Session::OutputFromState).
      return false;
    default:
      // Anything else: as composing again.
      Leave();
      return false;
  }
}

void LiveConversion::Show(commands::Command* command) {
  session_->OutputMode(command);
  commands::Output* output = command->mutable_output();
  output->clear_preedit();
  output->clear_candidate_window();
  // A block resized, in kana until the keys pause: the frontend asks again
  // when it is time to show it converted.
  const bool kana = kana_until_.has_value() &&
                    editor_->state() == live::State::kSelecting &&
                    !editor_->menu_open();
  if (kana) {
    const absl::Duration left = *kana_until_ - Clock::GetAbslTime();
    output->set_redraw_after_ms(static_cast<int32_t>(std::max<int64_t>(
        1, absl::ToInt64Milliseconds(absl::Ceil(left, absl::Milliseconds(1))))));
  }
  const live::LiveEditor::View view = editor_->GetView(kana);
  commands::Preedit* preedit = output->mutable_preedit();
  size_t pos = 0;
  for (const live::LiveEditor::Segment& segment : view.segments) {
    commands::Preedit::Segment* s = preedit->add_segment();
    s->set_value(segment.text);
    s->set_value_length(Util::CharsLen(segment.text));
    s->set_key(segment.reading);
    s->set_annotation(segment.highlighted
                          ? commands::Preedit::Segment::HIGHLIGHT
                          : commands::Preedit::Segment::UNDERLINE);
    if (segment.highlighted && !preedit->has_highlighted_position()) {
      preedit->set_highlighted_position(pos);
    }
    pos += Util::CharsLen(segment.text);
  }
  preedit->set_cursor(view.cursor);
  if (!view.candidates.empty()) {
    // A page of nine around the chosen one.
    commands::CandidateWindow* window = output->mutable_candidate_window();
    const size_t page = view.candidate / 9 * 9;
    // The Windows TIP shows the menu only when the category is set
    // explicitly (the proto default does not count there).
    window->set_category(commands::CONVERSION);
    window->set_size(view.candidates.size());
    window->set_position(preedit->has_highlighted_position()
                             ? preedit->highlighted_position()
                             : view.cursor);
    window->set_focused_index(view.candidate);
    for (size_t i = page; i < view.candidates.size() && i < page + 9; ++i) {
      commands::CandidateWindow::Candidate* c = window->add_candidate();
      c->set_index(i);
      c->set_value(view.candidates[i]);
      c->set_id(static_cast<int>(i));
      c->mutable_annotation()->set_shortcut(std::to_string(i - page + 1));
    }
  }
}

}  // namespace session
}  // namespace mozc
