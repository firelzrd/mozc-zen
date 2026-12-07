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

// The live editor: the state of live conversion once a cut is placed, as one
// model with explicit rules (see docs/design_doc/live_editor.md).
//
// The text is a list of blocks, each with its reading, what is shown and
// where that came from. What is on the screen is the blocks' displays one
// after another, and committing always takes a leading part of it. Only
// blocks made by the machine are converted again behind the user's back,
// and only within what the phase allows.
//
// The editor runs no conversion itself: it asks for them (TakeRequests():
// numbered requests) and takes their results as events (OnDisplay(),
// OnCandidates()), matching them by number; how and when the requests are
// run is the driver's (live_driver.h). It knows nothing of Mozc either:
// readings come in as text (the composer stays outside).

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
  kUser,     // fixed by the user (a candidate chosen, the block left)
  kSpoken,   // recognized from speech, as recognized
  kWord,     // a user dictionary word, as registered
};

struct Span {
  std::string reading;
  std::string display;
  Origin origin = Origin::kMachine;
  // Shown as its reading until converted (the machine has not converted it
  // yet): it may be replaced when the conversion comes, also while a
  // candidate is chosen (not after Enter).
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

enum class Phase {
  kNone,       // not active (composing, or nothing)
  kCutting,    // the cut after block `focus`, shown as its reading
  kChoosing,   // choosing a candidate of block `focus`
  kMoving,     // at block `focus`, as converted
  kReviewing,  // after committing up to a block; the rest as shown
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
    // The candidates of the focused block while choosing.
    std::vector<std::string> candidates;
    int candidate = -1;
    bool show_guide = false;
  };

  // Starts cutting with what was shown while composing (its spans, covering
  // the whole reading) and the cut after `cut` characters of the reading;
  // `left` is the text before the input (the context). `original`: what was
  // shown before the user changed it, if not `shown` (the conversion's
  // first display, where a candidate was chosen since), over the same
  // reading; see Original().
  void Start(std::vector<Span> shown, std::string left, size_t cut,
             std::vector<Span> original = {});
  // Starts moving between the blocks of what was shown (its spans, phrases
  // as converted): at the last one for `direction` < 0, else the first.
  void StartMoving(std::vector<Span> shown, std::string left, int direction,
                   std::vector<Span> original = {});
  bool active() const { return phase_ != Phase::kNone; }
  Phase phase() const { return phase_; }
  size_t focus() const { return focus_; }
  const std::vector<Span>& blocks() const { return blocks_; }

  // The conversions asked for since the last call, oldest first. The driver
  // answers candidates before the next event; displays when they are ready
  // (or never).
  std::vector<Request> TakeRequests();
  // A display came: for the latest display asked for, it replaces what the
  // phase allows (see the design, 3.4); for an older one it only fills
  // interim blocks where the reading ends the same (an approximation). True
  // if what is shown changed.
  bool OnDisplay(uint64_t id, std::vector<Span> spans);
  // Candidates came for the candidates asked for (others are dropped).
  void OnCandidates(uint64_t id, std::vector<std::string> candidates);

  // The whole reading (what the composer must have).
  std::string Reading() const;
  // What is shown.
  std::string Shown() const;
  // Where the composer edits for the cut: characters of Reading().
  size_t CutPosition() const;

  // Moves the cut (Cutting; from another phase it starts cutting the
  // focused block). At an end a fresh press wraps around, a repeat stops.
  bool MoveCut(int direction, bool repeat);
  // The cut before the focused block's first character / at its end.
  bool CutToStart();
  bool CutToEnd();
  // To the block before / after, fixing the one being cut. At an end a
  // fresh press wraps around, a repeat stops.
  bool MoveBlock(int direction, bool repeat);
  // Next / previous candidate of the focused block.
  bool Convert(int direction);
  // Candidate `index` of the focused block while choosing (a shortcut of
  // the candidate window); false if there is none such.
  bool Choose(size_t index);

  // The block the transliteration keys (F6-F10) act on: the focused one (the
  // first after Reviewing); none if it is empty (the block before the cut,
  // when nothing is before it).
  std::optional<size_t> TransliterationTarget() const;
  // Shows the target block as `text` (its reading as another script): the
  // user's choice, as a candidate chosen (origin kUser, no writer of the
  // model's); the editor is at that block, converting (Moving) from cutting
  // (the cut is left, as by MoveBlock) and from choosing; the other blocks
  // stay. False if there is no target or `text` is empty.
  bool ShowTargetAs(std::string text);

  // The reading after an edit at the cut, as the composer has it now: the
  // changed part is found by comparing with Reading() and goes to the block
  // being cut (or the rest, for a deletion after the cut). Deleting all
  // before the cut leaves the cut at the start. False if not active (or
  // nothing is left: the editor ends).
  bool SetReading(const std::string& reading);

  // Commits up to the focused block (everything in Reviewing, or when the
  // focused block is the last one): returns the text and the number of
  // reading characters it covers. The editor ends if nothing is left.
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
  // Commits all that is shown (Enter as a conventional input method's);
  // the editor ends.
  Committed CommitAll();
  // Ends the editor (back to composing).
  void Cancel();

  View GetView() const;

  // What was shown before the user changed anything (docs/design_doc/
  // zenz_learning.md §2: S0, a sentence, not the blocks): the display the
  // editor started with, over the reading committed since (the first
  // OriginalCommitted() characters) and Reading(). Where the reading was
  // edited, the reading (interim, not the model's) until the latest
  // display of the rest shows it, then that display.
  const std::vector<Span>& Original() const { return original_; }
  size_t OriginalCommitted() const { return original_committed_; }

  // The rules (see the design): empty if they hold, else what is wrong.
  std::string CheckInvariants(const std::string& reading) const;

 private:
  // What a candidates request is for.
  struct PendingCandidates {
    uint64_t id = 0;
    size_t block = 0;
    std::string reading;
    bool choose = false;  // to choose from (else: fixing the block)
    int direction = 1;
    bool from_cutting = false;  // the first candidate (else the next one)
    // Voice: what is shown then the text as recognized, first; a block
    // made over voice blocks: what it showed (see ShownBefore()).
    std::optional<std::string> shown;
    std::string asr;
  };

  std::string LeftOf(size_t index) const;
  // Commits blocks [0, end) (Commit(), CommitAll()).
  Committed CommitBlocks(size_t end);
  // Asks for the display of the rest after the focus.
  void ConvertRest();
  // Leaving the block being cut: fixed, with its best candidate.
  void FixFocused();
  uint64_t Ask(Request::Kind kind, std::string left, std::string reading,
               std::vector<FixedSpan> fixed = {}, bool words_first = false);
  // Asks for the candidates of the focused block, to fix it with the best
  // one (leaving the block being cut) or to choose from.
  void AskCandidates(bool choose, int direction);
  std::vector<Span> SliceRest(const std::vector<Span>& old_rest,
                              const std::string& reading) const;
  // The rest (after the focus) with `spans` of its reading where it is the
  // machine's, its voice blocks as they are; nullopt where a span runs over
  // a voice block's edge.
  std::optional<std::vector<Span>> KeepVoice(
      const std::vector<Span>& spans) const;
  // The rest (after the focus) can be converted again: the machine's and
  // voice blocks only.
  bool RestReplaceable() const;
  // The displays of reference_ that make up the reading of block `index`
  // exactly, joined, where one of them is a voice block's: what the block
  // showed before it was cut (voice_segments.md §5 ⑥); else nullopt.
  std::optional<std::string> ShownBefore(size_t index) const;
  // The interim blocks after the focus replaced by `spans` (covering the
  // rest's reading) where they fit them exactly.
  void ReplaceInterimWith(const std::vector<Span>& spans);
  // The interim blocks after the focus from `spans` of another reading,
  // where the reading ends the same (still interim).
  void ApproximateInterim(std::vector<Span> spans);
  // The interim blocks after the focus from reference_.
  void FillFromReference();
  // reference_ with `rest` (spans of the rest's reading) as its end.
  void UpdateReference(const std::vector<Span>& rest);
  bool HasInterimRest() const;
  // The reading's characters [begin, end) replaced by `inserted` in
  // original_ (positions in Reading()).
  void EditOriginal(size_t begin, size_t end, const std::string& inserted);
  // The interim spans of original_ in the rest (after the focus) shown by
  // `spans` (the latest display of the rest), where they fit them exactly.
  void FillOriginal(const std::vector<Span>& spans);

  std::string left_;
  std::vector<Span> blocks_;
  // Original(), OriginalCommitted().
  std::vector<Span> original_;
  size_t original_committed_ = 0;
  // The best display known for the whole reading (what was shown while
  // composing, updated by conversions of the rest): the interim blocks
  // take from it where the reading ends the same.
  std::vector<Span> reference_;
  Phase phase_ = Phase::kNone;
  size_t focus_ = 0;
  std::vector<std::string> candidates_;
  int candidate_ = -1;
  // The requests not taken yet, the numbers given, the latest display
  // asked for (its number and the reading of the rest it covers) and the
  // candidates waited for.
  std::vector<Request> requests_;
  uint64_t next_id_ = 0;
  uint64_t display_id_ = 0;
  std::string display_reading_;
  std::optional<PendingCandidates> pending_candidates_;
};

}  // namespace live
}  // namespace mozc

#endif  // MOZC_LIVE_LIVE_EDITOR_H_
