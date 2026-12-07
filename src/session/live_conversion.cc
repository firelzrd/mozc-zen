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
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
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

// A key name of a keymap file ("Ctrl k", "Shift Right") in symbols.
std::string KeySymbols(absl::string_view name) {
  std::string out;
  for (absl::string_view part : absl::StrSplit(name, ' ', absl::SkipEmpty())) {
    const std::string lower = absl::AsciiStrToLower(part);
    if (lower == "shift") out += "⇧";
    else if (lower == "ctrl") out += "⌃";
    else if (lower == "alt") out += "⌥";
    else if (lower == "left") out += "←";
    else if (lower == "right") out += "→";
    else if (lower == "up") out += "↑";
    else if (lower == "down") out += "↓";
    else if (lower == "space") out += "␣";
    else if (lower == "enter") out += "⏎";
    else if (lower == "backspace") out += "⌫";
    else if (lower == "tab") out += "⇥";
    else if (lower == "esc" || lower == "escape") out += "Esc";
    else if (part.size() == 1) out += absl::AsciiStrToUpper(part);
    else out += std::string(part);
  }
  return out;
}

}  // namespace

std::string LiveConversion::Guide() const {
  const keymap::KeyMapManager& keymap = context()->GetKeyMapManager();
  // Only how to leave the cut (moving it and between the blocks are the
  // conventional keys); that it shows also tells the cut from the
  // whole-sentence candidates. Esc if it cancels, else the first key that
  // does.
  const std::vector<std::string> cancels =
      keymap.GetConversionKeyNames("Cancel");
  std::string cancel = "Esc";
  if (!cancels.empty() &&
      std::none_of(cancels.begin(), cancels.end(), [](const std::string& n) {
        return absl::AsciiStrToLower(n) == "esc" ||
               absl::AsciiStrToLower(n) == "escape";
      })) {
    cancel = KeySymbols(cancels.front());
  }
  return absl::StrCat(cancel, " 解除");
}

// The live editor.

bool LiveConversion::active() const {
  return editor_ != nullptr && editor_->active();
}

bool LiveConversion::FromComposing(commands::Command* command) {
  // Under live conversion what is composed is shown converted: a key does
  // what the conversion keymap binds it to (moving between the segments
  // moves between the phrases shown, resizing places the cut), in every
  // keymap style.
  if (!session_->IsLiveConversion() || context()->state() != ImeContext::COMPOSITION ||
      context()->composer().Empty()) {
    return false;
  }
  keymap::ConversionState::Commands conversion = keymap::ConversionState::NONE;
  if (!context()->GetKeyMapManager().GetCommandConversion(
          command->input().key(), &conversion)) {
    return false;
  }
  switch (conversion) {
    case keymap::ConversionState::SEGMENT_FOCUS_LEFT:
    case keymap::ConversionState::MOVE_BLOCK_LEFT:
      return Enter(command, /*cut=*/false, -1);
    case keymap::ConversionState::SEGMENT_FOCUS_RIGHT:
    case keymap::ConversionState::MOVE_BLOCK_RIGHT:
      return Enter(command, /*cut=*/false, +1);
    case keymap::ConversionState::SEGMENT_WIDTH_SHRINK:
    case keymap::ConversionState::MOVE_CUT_LEFT:
      return Enter(command, /*cut=*/true, -1);
    case keymap::ConversionState::SEGMENT_WIDTH_EXPAND:
    case keymap::ConversionState::MOVE_CUT_RIGHT:
      return Enter(command, /*cut=*/true, +1);
    default:
      return false;
  }
}

void LiveConversion::TakeInPrediction(EngineConverterInterface* converter) {
  // As typed, also over a pending romaji (the composer's table decides).
  const std::string key = converter->GetPredictionReading();
  if (!key.empty()) context()->mutable_composer()->TakeInReading(key);
}

bool LiveConversion::Enter(commands::Command* command, const bool cut,
                              const int direction, const bool edge) {
  if (!session_->IsLiveConversion() || context()->composer().Empty() ||
      !(context()->state() &
        (ImeContext::COMPOSITION | ImeContext::CONVERSION))) {
    return false;
  }
  EngineConverterInterface* converter = context()->mutable_converter();
  converter->SetLiveContext(context()->client_context());
  // Predicting (Tab): the live editor starts from the prediction shown, as
  // if its whole reading had been typed: the predicted part joins the
  // composer (it stays there when the cut is undone, as typed text does).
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
  const std::string& left = context()->client_context().preceding_text();
  if (cut) {
    // Left: the cut one character before the end; Right (around): before
    // the first character; the edge (End): at the end.
    const size_t length =
        Util::CharsLen(context()->composer().GetStringForPreedit());
    editor_->Start(std::move(shown), left,
                   edge ? length : (direction < 0 ? length - 1 : 0),
                   std::move(original));
  } else {
    // Moving between the phrases shown.
    editor_->StartMoving(std::move(shown), left, direction,
                         std::move(original));
  }
  driver_->Run(/*repeating=*/false);
  if (!editor_->active()) return false;
  if (!Checked(command)) return true;
  command->mutable_output()->set_consumed(true);
  Show(command);
  return true;
}

bool LiveConversion::Checked(commands::Command* command) {
  const std::string broken = editor_->CheckInvariants(
      context()->composer().GetStringForPreedit());
  if (broken.empty()) return true;
  // Never stuck in a broken state: composing again with the reading.
  LOG(DFATAL) << "live editor: " << broken;
  editor_->Cancel();
  End(command);
  return false;
}

void LiveConversion::End(commands::Command* command) {
  if (editor_ != nullptr && editor_->active()) {
    editor_->Cancel();
  }
  if (driver_ != nullptr) driver_->Reset();
  command->mutable_output()->set_consumed(true);
  if (context()->composer().Empty()) {
    session_->ToPrecomposition();
    session_->Output(command);
    return;
  }
  context()->mutable_composer()->MoveCursorToEnd();
  session_->SetState(ImeContext::COMPOSITION);
  if (session_->Suggest(command->input())) {
    session_->Output(command);
  } else {
    session_->OutputComposition(command);
  }
}

template <typename EditFn>
void LiveConversion::EditAtCut(commands::Command* command, EditFn edit) {
  composer::Composer* composer = context()->mutable_composer();
  composer->MoveCursorTo(editor_->CutPosition());
  edit(composer);
  command->mutable_output()->set_consumed(true);
  const bool on = editor_->SetReading(composer->GetStringForPreedit());
  driver_->Run(/*repeating=*/false);
  if (!on) {
    End(command);  // nothing before the cut: composing again
    return;
  }
  if (!Checked(command)) return;
  Show(command);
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

void LiveConversion::Commit(commands::Command* command, const bool all) {
  const live::LiveEditor::Committed committed =
      all ? editor_->CommitAll() : editor_->Commit();
  driver_->Run(/*repeating=*/false);
  command->mutable_output()->set_consumed(true);
  if (!committed.text.empty()) {
    // Learned as Space's conversions are (Mozc's learning and zenz's),
    // after what was committed before.
    context()->mutable_converter()->CommitLiveBlocks(
        context()->composer(), context()->client_context(),
        RecordOf(committed));
    context()->mutable_composer()->DeleteRange(0, committed.reading_chars);
  }
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value(committed.text);
  result.set_key(committed.text);
  if (!editor_->active()) {
    // Everything committed.
    context()->mutable_composer()->Reset();
    session_->ToPrecomposition();
    session_->Output(command);
  } else {
    context()->mutable_composer()->MoveCursorToEnd();
    if (!Checked(command)) {
      if (!committed.text.empty()) {
        *command->mutable_output()->mutable_result() = result;
      }
      return;
    }
    Show(command);
  }
  if (!committed.text.empty()) {
    *command->mutable_output()->mutable_result() = result;
    // The committed text is the context of what follows.
    commands::Context* client = context()->mutable_client_context();
    client->set_preceding_text(client->preceding_text() + committed.text);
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

void LiveConversion::CommitAndType(commands::Command* command) {
  // All that is shown, as Enter's commit of all whatever the user's Enter
  // setting (learned once, here)...
  Commit(command, /*all=*/true);
  commands::Output* output = command->mutable_output();
  commands::Result committed = std::move(*output->mutable_result());
  command->clear_output();
  // ... then the key as the first of the next text, as Mozc's conversion
  // does (Session::InsertCharacter in the conversion state). The context
  // kept is the one with the committed text.
  const commands::KeyEvent& key = command->input().key();
  if (key.input_style() == commands::KeyEvent::DIRECT_INPUT) {
    context()->mutable_composer()->InsertCharacterKeyEvent(key);
    session_->CommitCompositionDirectly(command);
  } else {
    session_->InsertCharacter(command);
  }
  output->set_consumed(true);
  if (committed.value().empty()) return;
  if (output->has_result()) {
    // The key committed at once too: after the text.
    committed.set_value(committed.value() + output->result().value());
    committed.set_key(committed.key() + output->result().key());
  }
  *output->mutable_result() = std::move(committed);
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
  driver_->Run(/*repeat=*/command->input().key().is_auto_repeat());
  if (!Checked(command)) return;
  command->mutable_output()->set_consumed(true);
  Show(command);
}

bool LiveConversion::HandleKey(commands::Command* command) {
  if (context()->state() != ImeContext::COMPOSITION ||
      context()->composer().Empty()) {
    editor_->Cancel();  // left behind by another path
    return false;
  }
  context()->mutable_converter()->SetLiveContext(context()->client_context());
  const commands::KeyEvent& key = command->input().key();
  const bool repeat = key.is_auto_repeat();
  const live::Phase phase = editor_->phase();
  auto done = [&](bool handled) {
    driver_->Run(repeat);
    if (!handled) {
      command->mutable_output()->set_consumed(true);
    } else if (!Checked(command)) {
      return true;
    }
    command->mutable_output()->set_consumed(true);
    Show(command);
    return true;
  };
  // The candidate window's shortcuts (1-9 on the page shown) choose; one
  // without a candidate is typed, as below.
  if (phase == live::Phase::kChoosing) {
    if (const int shortcut = Shortcut(key); shortcut > 0) {
      const int page = editor_->GetView().candidate / 9 * 9;
      if (editor_->Choose(page + shortcut - 1)) return done(true);
    }
  }
  const keymap::KeyMapManager& keymap = context()->GetKeyMapManager();
  // Deleting and typing edit the text (after Enter on a block, as
  // composing again).
  keymap::CompositionState::Commands as_composing =
      keymap::CompositionState::NONE;
  if (keymap.GetCommandComposition(key, &as_composing) &&
      (as_composing == keymap::CompositionState::BACKSPACE ||
       as_composing == keymap::CompositionState::DEL)) {
    if (phase == live::Phase::kReviewing) {
      End(command);
      command->clear_output();
      return false;  // composing handles it
    }
    if (phase == live::Phase::kChoosing &&
        as_composing == keymap::CompositionState::BACKSPACE) {
      End(command);  // the cut cancelled
      return true;
    }
    if (as_composing == keymap::CompositionState::BACKSPACE) {
      EditAtCut(command, [](composer::Composer* c) { c->Backspace(); });
    } else {
      EditAtCut(command, [](composer::Composer* c) { c->Delete(); });
    }
    return true;
  }
  keymap::ConversionState::Commands command_type =
      keymap::ConversionState::NONE;
  if (!keymap.GetCommandConversion(key, &command_type)) {
    return done(false);
  }
  switch (command_type) {
    case keymap::ConversionState::INSERT_CHARACTER:
      if (phase == live::Phase::kReviewing) {
        End(command);
        command->clear_output();
        return false;  // composing handles it
      }
      if (phase == live::Phase::kChoosing) {
        CommitAndType(command);
        return true;
      }
      EditAtCut(command, [&](composer::Composer* c) {
        c->InsertCharacterKeyEvent(key);
      });
      return true;
    case keymap::ConversionState::SEGMENT_WIDTH_SHRINK:
    case keymap::ConversionState::MOVE_CUT_LEFT:
      return done(editor_->MoveCut(-1, repeat));
    case keymap::ConversionState::SEGMENT_WIDTH_EXPAND:
    case keymap::ConversionState::MOVE_CUT_RIGHT:
      return done(editor_->MoveCut(+1, repeat));
    case keymap::ConversionState::SEGMENT_FOCUS_LEFT:
    case keymap::ConversionState::MOVE_BLOCK_LEFT:
      return done(editor_->MoveBlock(-1, repeat));
    case keymap::ConversionState::SEGMENT_FOCUS_RIGHT:
    case keymap::ConversionState::MOVE_BLOCK_RIGHT:
      return done(editor_->MoveBlock(+1, repeat));
    case keymap::ConversionState::SEGMENT_FOCUS_FIRST:
      return done(editor_->CutToStart());
    case keymap::ConversionState::SEGMENT_FOCUS_LAST:
      return done(editor_->CutToEnd());
    case keymap::ConversionState::CONVERT_NEXT:
    case keymap::ConversionState::CONVERT_NEXT_PAGE:
      return done(editor_->Convert(+1));
    case keymap::ConversionState::CONVERT_PREV:
    case keymap::ConversionState::CONVERT_PREV_PAGE:
      return done(editor_->Convert(-1));
    case keymap::ConversionState::CONVERT_TO_HIRAGANA:
    case keymap::ConversionState::DISPLAY_AS_HIRAGANA:
      Transliterate(command, Script::kHiragana);
      return true;
    case keymap::ConversionState::CONVERT_TO_FULL_KATAKANA:
    case keymap::ConversionState::DISPLAY_AS_FULL_KATAKANA:
      Transliterate(command, Script::kFullKatakana);
      return true;
    case keymap::ConversionState::CONVERT_TO_HALF_KATAKANA:
    case keymap::ConversionState::DISPLAY_AS_HALF_KATAKANA:
      Transliterate(command, Script::kHalfKatakana);
      return true;
    case keymap::ConversionState::CONVERT_TO_HALF_WIDTH:
    case keymap::ConversionState::TRANSLATE_HALF_WIDTH:
      Transliterate(command, Script::kHalfWidth);
      return true;
    case keymap::ConversionState::CONVERT_TO_FULL_ALPHANUMERIC:
    case keymap::ConversionState::TRANSLATE_FULL_ASCII:
      Transliterate(command, Script::kFullAscii);
      return true;
    case keymap::ConversionState::CONVERT_TO_HALF_ALPHANUMERIC:
    case keymap::ConversionState::TRANSLATE_HALF_ASCII:
      Transliterate(command, Script::kHalfAscii);
      return true;
    case keymap::ConversionState::SWITCH_KANA_TYPE:
      Transliterate(command, Script::kSwitchKana);
      return true;
    case keymap::ConversionState::COMMIT: {
      // Enter: all that is shown, or up to the block (the rest as shown,
      // the next Enter commits it) by the user's setting; read here, so a
      // change applies at once.
      const bool to_block =
          context()->GetConfig().zen_config().enter_commits_to_block();
      Commit(command, /*all=*/!to_block);
      return true;
    }
    case keymap::ConversionState::COMMIT_SEGMENT:
      Commit(command, /*all=*/false);
      return true;
    case keymap::ConversionState::CANCEL:
    case keymap::ConversionState::CANCEL_AND_IME_OFF:
      End(command);
      return true;
    default:
      // Anything else: as composing again (e.g. CommitReading).
      End(command);
      command->clear_output();
      return false;
  }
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
      // The display is sent either way (the frontend redraws from it).
      command->mutable_output()->set_consumed(true);
      driver_->OnBackgroundUpdate();
      if (Checked(command)) Show(command);
      return true;
    case commands::SessionCommand::SUBMIT:
      // All of it, as shown.
      while (editor_->active()) {
        const std::string before =
            command->output().result().value();
        Commit(command, /*all=*/false);
        command->mutable_output()->mutable_result()->set_value(
            before + command->output().result().value());
        command->mutable_output()->mutable_result()->set_key(
            command->output().result().value());
      }
      return true;
    default:
      // Anything else (spoken text, the reading committed, ...): as
      // composing again.
      editor_->Cancel();
      context()->mutable_composer()->MoveCursorToEnd();
      return false;
  }
}

void LiveConversion::Show(commands::Command* command) {
  session_->OutputMode(command);
  commands::Output* output = command->mutable_output();
  output->clear_preedit();
  output->clear_candidate_window();
  const live::LiveEditor::View view = editor_->GetView();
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
  if (view.show_guide) output->set_live_guide(Guide());
}

}  // namespace session
}  // namespace mozc
