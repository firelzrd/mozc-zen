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


#ifndef MOZC_LIVE_LIVE_EDITOR_H_
#define MOZC_LIVE_LIVE_EDITOR_H_

// The live editor: live conversion's blocks (phrases), choosing and
// correcting them, as one model with explicit rules (see
// docs/design_doc/live_editor.md).
//
// The text is a list of blocks, each with its reading, what is shown and
// where that came from. What is on the screen is the blocks' displays one
// after another, and committing always takes a leading part of it. There are
// two states: composing (a caret, at the end or inside) and selecting (one
// block highlighted, with or without its menu of candidates). What the user
// fixed stays in both; only blocks made by the machine are converted again,
// and only within what the state allows.
//
// The editor runs no conversion itself: it asks for them (TakeRequests():
// numbered requests) and takes their results as events (OnDisplay(),
// OnQuick(), OnCandidates()), matching them by number; how and when the
// requests are run is the driver's (live_driver.h). It knows nothing of Mozc
// either: readings come in as text (the composer stays outside).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "zenz/applied_unit.h"

namespace mozc {
namespace live {

// Who wrote a character of what is shown (docs/design_doc/voice_segments.md
// §3, zenz_learning.md §2).
enum class Writer {
  kModel,  // the model (zenz)
  kAsr,    // speech recognition, as recognized
  kWord,   // a user dictionary word put on a voice result
  kOther,  // anything else (Mozc, the reading, ...)
};

enum class Origin {
  kMachine,  // made by conversion; may be converted again
  kUser,     // fixed by the user (a candidate chosen, resized, a script)
  kSpoken,   // recognized from speech, as recognized
  kWord,     // a user dictionary word, as registered
};

struct Span {
  std::string reading;
  std::string display;
  Origin origin = Origin::kMachine;
  // What is shown is only for now (its conversion has not come yet): it may
  // be replaced when that comes, also while a candidate is chosen.
  bool interim = false;
  // Who wrote each character of `display`; of another length (e.g. empty):
  // kOther for all.
  std::vector<Writer> writer;
  // Of a block of a voice result (docs/design_doc/voice_segments.md): its
  // text as recognized, the candidate after what is shown (kept when the
  // user chooses another, for going back to it).
  std::string asr;
  // What a learned surface of zenz wrote each character of `display` by
  // (null where it did not; zenz_learning.md §5.2), as `writer`: carried to
  // the commit; empty: none.
  std::vector<zenz::AppliedRef> applied;
  // Interim, and to be converted by itself as one block (a block resized, or
  // edited in its reading), not with what is around it.
  bool alone = false;
};

// Spoken and user dictionary word blocks: shown as they are, never
// converted again (voice_segments.md V6).
inline bool IsVoice(const Span& span) {
  return span.origin == Origin::kSpoken || span.origin == Origin::kWord;
}

// A part of a request's reading to be shown as it is (a voice block): where
// it starts (characters of the reading), its reading and display.
struct FixedSpan {
  size_t start = 0;
  std::string reading;
  std::string display;

  bool operator==(const FixedSpan&) const = default;
};

// A conversion the editor asks for.
struct Request {
  enum Kind {
    kDisplay,     // the display of `reading` (kana where unsure)
    kBlock,       // the same for one block by itself; a quick one first
    kCandidates,  // the candidates of one block, best first
  };
  uint64_t id = 0;
  Kind kind = kDisplay;
  std::string left;  // the text before (the context)
  std::string reading;
  // A display: the parts shown as they are, converted around (in the left
  // context of what follows them); the result's spans for them are not
  // used (voice_segments.md §5 ④).
  std::vector<FixedSpan> fixed;
  // Candidates: the user dictionary's words of the reading first (a word
  // block, voice_segments.md §5 ⑤).
  bool words_first = false;
};

enum class State {
  kNone,       // not active: nothing held here, composing is the session's
  kComposing,  // a caret: at the end, or in an open block
  kSelecting,  // a block highlighted, with or without its menu
};

class LiveEditor {
 public:
  struct Segment {
    std::string text;
    std::string reading;
    bool highlighted = false;
  };
  struct View {
    std::vector<Segment> segments;
    size_t cursor = 0;  // in characters of the shown text
    // The menu of the selected block, if open.
    std::vector<std::string> candidates;
    int candidate = -1;
  };

  // Starts with what is shown (its spans, covering the whole reading) as the
  // blocks: composing with the caret at the end, nothing changed yet. The
  // operation that started it follows. `left` is the text before the input
  // (the context). `original`: what was shown before the user changed it, if
  // not `shown` (the conversion's first display, where a candidate was
  // chosen since), over the same reading; see Original().
  void Start(std::vector<Span> shown, std::string left,
             std::vector<Span> original = {});
  bool active() const { return state_ != State::kNone; }
  State state() const { return state_; }
  bool menu_open() const { return menu_.has_value(); }
  // Composing with the caret in (at the end of) an open block.
  bool caret_inside() const { return open_.has_value(); }
  size_t focus() const { return focus_; }
  const std::vector<Span>& blocks() const { return blocks_; }
  // There is a block the user fixed.
  bool HasFixed() const;
  // Composing needs the editor: something the user fixed, the caret inside,
  // or the blocks to stay as shown until the next edit.
  bool NeededForComposing() const;

  // The conversions asked for since the last call, oldest first. The driver
  // answers candidates and the quick displays before the next event;
  // displays when they are ready (or never).
  std::vector<Request> TakeRequests();
  // A display came: for the latest asked for, it replaces what the state
  // allows (the design, 5); for an older one it only fills interim blocks
  // where the reading is still the same. True if what is shown changed.
  bool OnDisplay(uint64_t id, std::vector<Span> spans);
  // A display of a kBlock request to show until its own comes.
  void OnQuick(uint64_t id, const std::string& display);
  // Candidates came for the candidates asked for (others are dropped).
  void OnCandidates(uint64_t id, std::vector<std::string> candidates);

  // The whole reading (what the composer must have).
  std::string Reading() const;
  // What is shown.
  std::string Shown() const;
  // Where the composer edits: the caret composing, the right edge of the
  // selected block selecting; in characters of Reading().
  size_t CaretPosition() const;

  // Selecting. At an end a fresh press wraps around, a repeat stops.
  //
  // To the block before / after; from composing the last / first (at the
  // end) or the one next to the caret.
  bool MoveFocus(int direction, bool repeat);
  bool FocusFirst();
  bool FocusLast();
  // Moves the right edge of the block by one character; never empty. From
  // composing at the end all is one block: all but the last character, or
  // the first; for `direction` < 0 only what is after the last block the
  // user fixed, or also what is fixed with `whole` (a candidate chosen for
  // the whole sentence).
  bool Resize(int direction, bool repeat, bool whole = false);
  // Opens the menu of the selected block, or its next / previous candidate.
  // Composing at the end: the menu of what is after the last block the user
  // fixed, as one block; inside: the block edited is selected, no menu.
  bool Convert(int direction);
  // Candidate `index` of the menu (a shortcut of the candidate window);
  // false if there is none such.
  bool Choose(size_t index);
  // The block the transliteration keys (F6-F10) act on: the one selected, or
  // the open one; none if there is none or it is empty.
  std::optional<size_t> TransliterationTarget() const;
  // Shows the target block as `text` (its reading as another script): the
  // user's choice, as a candidate chosen; it is selected then, without a
  // menu. False if there is no target or `text` is empty.
  bool ShowTargetAs(std::string text);

  // Back to composing, the caret at the end: nothing deleted, what is shown
  // stays until the next edit; a candidate of an open menu is given up.
  bool Return();
  // To composing for text typed at the end (the edit follows).
  bool ComposeAtEnd();
  // The selected block opened: shown as its reading with the caret at its
  // right edge (the edit there follows).
  bool OpenAtEdge();
  // The caret before the first character / at the end.
  bool CaretToStart();
  bool CaretToEnd();

  // Composing: the reading after an edit at the caret, as the composer has
  // it now, with the caret after `caret` characters; the last `pending`
  // characters are romaji still being typed (only at the end). An edit at
  // the end keeps the blocks before the change; one in the open block keeps
  // the others. False if not active (or nothing is left: the editor ends).
  bool SetReading(const std::string& reading, size_t caret,
                  size_t pending = 0);
  // Blocks (a voice result) put at the end.
  bool Append(std::vector<Span> spans);

  // Commits up to the selected block (composing: everything): returns the
  // text and the number of reading characters it covers. The rest stays as
  // shown, composing; the editor ends if nothing is left.
  struct Committed {
    std::string text;
    size_t reading_chars = 0;
    // The blocks committed, and the reading of the block after them (empty:
    // none).
    std::vector<Span> blocks;
    std::string following;
    // What was shown before the user changed it (Original()) and where the
    // blocks start in its reading.
    std::vector<Span> original;
    size_t original_offset = 0;
  };
  Committed Commit();
  // Commits all that is shown; the editor ends.
  Committed CommitAll();
  // Commits the first `count` blocks while composing at the end (a long
  // input); composing goes on.
  Committed CommitFirst(size_t count);
  // Ends the editor (what the user fixed is given up).
  void Cancel();

  // What is shown; with `resize_kana`, while selecting without a menu, the
  // selected block and the one after it as their readings (a block being
  // resized: where the cut is in the reading; live_editor.md §3).
  View GetView(bool resize_kana = false) const;

  // What was shown before the user changed anything (docs/design_doc/
  // zenz_learning.md §2: S0, a sentence, not the blocks): the display the
  // editor started with, over the reading committed since (the first
  // OriginalCommitted() characters) and Reading(). Where the reading was
  // edited, the reading (interim, not the model's) until the latest display
  // shows it, then that display.
  const std::vector<Span>& Original() const { return original_; }
  size_t OriginalCommitted() const { return original_committed_; }

  // The rules (see the design): empty if they hold, else what is wrong.
  std::string CheckInvariants(const std::string& reading) const;

 private:
  // A display asked for: where its reading starts (characters of Reading()).
  struct Asked {
    uint64_t id = 0;
    size_t start = 0;
    std::string reading;
    bool block = false;
  };
  struct Menu {
    std::vector<std::string> candidates;  // empty: not come yet
    int index = -1;
    uint64_t id = 0;  // the request of the candidates
    int direction = 1;
    std::vector<Span> before;  // the block (or blocks) before it was opened
  };

  bool at_end() const {
    return state_ == State::kComposing && !open_.has_value();
  }
  // Where block `index` starts in Reading().
  size_t StartOf(size_t index) const;
  // The number of blocks up to the last one the user fixed.
  size_t AfterFixed() const;
  std::string LeftOf(size_t index) const;
  Committed CommitBlocks(size_t end);
  uint64_t Ask(Request::Kind kind, std::string left, std::string reading);
  // Asks for the next conversion: of a block to be converted by itself, else
  // of the interim blocks and those the last operation has converted again
  // (after the block resized, or after the fixed ones while typing).
  void AskNext();
  void AskCandidates(int direction);
  // Whether a display may replace block `index` (the design, 5); `latest`:
  // it is the latest asked for, else only interim ones.
  bool Replaceable(size_t index, bool latest) const;
  // The blocks within [start, start + the spans' reading) that may be
  // replaced by the spans that cover exactly them.
  void Replace(size_t start, const std::vector<Span>& spans, bool latest);
  // `old_rest` over `reading`, which ends as it does: what was shown where
  // the reading is the same, the new front as its reading, interim.
  std::vector<Span> SliceRest(const std::vector<Span>& old_rest,
                              const std::string& reading) const;
  // The selected block's reading was changed by resizing: shown as before
  // where the reference has it, else to be converted by itself.
  void ShowResized();
  // Selecting from composing: the blocks as they are become the reference.
  void ToSelecting(size_t focus);
  // The open block is closed: to be converted by itself, or gone if empty.
  // Returns its index (of the block after it if it is gone).
  size_t CloseOpen(bool* gone);
  // The menu closed, the candidate chosen kept (or given up).
  void CloseMenu(bool keep);
  // Shows candidate `index` of the menu.
  void Put(int index);
  // The reading's characters [begin, end) replaced by `inserted` in
  // original_ (positions in Reading()).
  void EditOriginal(size_t begin, size_t end, const std::string& inserted);
  void EditOriginalTo(const std::string& reading);
  // original_ shown by `spans` (the latest display) from `start` on: where
  // interim; all of it for text still being typed (`typed`).
  void FillOriginal(size_t start, const std::vector<Span>& spans, bool typed);

  State state_ = State::kNone;
  std::string left_;
  std::vector<Span> blocks_;
  size_t focus_ = 0;            // selecting
  std::optional<Menu> menu_;    // selecting
  std::optional<size_t> open_;  // composing: the block the caret is in
  // Composing at the end: text was typed there since (the blocks after the
  // last fixed one are converted again); or what is shown is held.
  bool typed_ = false;
  bool held_ = false;
  // Selecting: the selected block was resized (what is after it is converted
  // again).
  bool resized_ = false;
  size_t pending_ = 0;  // the characters of the last block that are romaji
  // Original(), OriginalCommitted().
  std::vector<Span> original_;
  size_t original_committed_ = 0;
  // What was shown when selecting started, updated by conversions: a block
  // resized back to one of its phrases shows it at once.
  std::vector<Span> reference_;
  std::vector<Request> requests_;
  uint64_t next_id_ = 0;
  uint64_t latest_id_ = 0;  // the latest display
  std::vector<Asked> asked_;
};

}  // namespace live
}  // namespace mozc

#endif  // MOZC_LIVE_LIVE_EDITOR_H_
