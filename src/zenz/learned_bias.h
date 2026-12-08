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

#ifndef MOZC_ZENZ_LEARNED_BIAS_H_
#define MOZC_ZENZ_LEARNED_BIAS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "zen/form/form_layer.h"
#include "zenz/applied_unit.h"
#include "zenz/reading_alignment.h"

namespace mozc::zenz {

// What zenz learns from the user (docs/design_doc/zenz_learning.md): a
// surface the user prefers for a reading, pushed while decoding by a bonus
// on the logits of the tokens that write it (§6). A soft bias: the context
// may still decide otherwise.

// The kind of a learned entry (§3): it decides how much the entry's
// strength depends on the context (StrengthPolicy).
enum class LearnedKind {
  kName,          // a proper noun (people, places, organizations)
  kDictionary,    // a user dictionary word that is not a proper noun
  kOrthographic,  // the same word written otherwise (子供 / 子ども, 猫 / ねこ)
  kHomophone,     // any other (機会 / 機械)
};

// A context an entry was recorded in (§4), as Mozc's segment learning keys
// its features on the neighbouring segments.
struct LearnedContext {
  std::string left;   // the previous segment's surface, as committed
  std::string left2;  // the surface of the segment before that
  std::string right;  // the reading that followed (hiragana)
  // The correction was made at the end of the text (nothing followed): a
  // context of its own, matching only an end (ctx-learn: conflicts).
  bool right_end = false;
  // How many times this correction was recorded in this context (the same
  // reading, original, surface and context again: the output was still
  // wrong); StrengthPolicy turns it into a strength. 0: the context is only
  // known by the losses below (the output of this entry was committed as
  // something else there; it claims nothing).
  uint32_t count = 1;
  // How many times the output of this entry came out where the context
  // matched and the user then committed something else for it (the
  // evidence against it: LearningPolicy turns the wins, `count`, and these
  // losses into a strength; as many as wins push nothing).
  uint32_t losses = 0;
  // How much more probable zenz found its own output than the corrected one
  // when the correction was made (the log probability of the whole
  // sentence shown minus that of the sentence corrected, the model's own,
  // without any bonus; 0 when the corrected one was as probable or more),
  // and the model it was measured with (ModelIdentityOf); gap_model 0: not
  // measured (a file written before, or the model was not there). It sizes
  // the bonus (StrengthPolicy) for the model it was measured with only.
  double gap = 0.0;
  uint64_t gap_model = 0;
  // The bag of the sentence the correction was made in: ReadingGrams of
  // its reading without the entry's own reading (the sentence's words
  // beyond what `right` reaches too; zenz_learning.md section 10). Sorted;
  // empty: a context made before the bag, which matches by left and right
  // only.
  std::vector<uint32_t> words;
};

// The bag of words of a reading (hiragana; katakana is taken as hiragana):
// the hashes of its character grams (learning_policy::kGramChars), sorted
// and without repeats, the grams made of function words only left out, and
// the grams of
// `own` (the reading of the learned entry itself) left out: the same
// bag at the time of the correction and of the conversion, whatever the
// segmentation was. At most learning_policy::kMaxWords (the smallest
// hashes), for a stored bag; `limit` 0: all.
std::vector<uint32_t> ReadingGrams(absl::string_view reading,
                                   absl::string_view own, size_t limit = 0);

// How many of two sorted bags' hashes are the same.
size_t SharedWords(const std::vector<uint32_t>& a,
                   const std::vector<uint32_t>& b);

// ctx-learn (conflicting corrections): how a conflicted entry's contexts
// are scored. score = right_weight * (chars of the common prefix of the
// recorded right reading and the reading after the entry; an end context
// matches an end only, as 1 char) + left_weight * (chars of the left
// surfaces that end the text before the entry).
struct ConflictScoring {
  double right_weight = 1.5;
  double left_weight = 1.0;
  // Per word (gram) of the context's bag that the input's bag has too
  // (zenz_learning.md section 10.5).
  double word_weight = 0.5;
};
void SetConflictScoring(const ConflictScoring& scoring);

struct LearnedEntry {
  std::string reading;  // hiragana (katakana is taken as hiragana)
  // What zenz wrote for the reading before the user corrected it to
  // `surface`; empty for dictionary words.
  std::string original;
  std::string surface;
  LearnedKind kind = LearnedKind::kHomophone;
  // Whether the entry applies only where zenz would write `original` (the
  // trigger, §6): set by the classifier where the kind does not establish
  // that the two are the same word (kHomophone, kOrthographic with an
  // all-kana side). A triggered entry without an original never applies.
  bool triggered = false;
  std::vector<LearnedContext> contexts;  // none for dictionary words
  // A user dictionary word of high priority (§7.5): where it may start and
  // the output is surely there, it is written rather than pushed, its
  // surface forced from its first token (Tracker::Forced), at each of its
  // starts. LearnedBias clears it for entries that share their reading.
  bool forced = false;
};

// A segment of Mozc's conversion of the input: where it starts (in
// characters of the input's reading) and its content key (the reading of
// its content word). A user dictionary word (an entry without an original)
// applies only where one of them has its reading (§6: where it is a word of
// its own, not inside another).
struct MozcSegment {
  size_t start = 0;
  std::string content_key;
  bool operator==(const MozcSegment&) const = default;
};

// How one of an entry's contexts matches where the entry may start.
struct ContextMatch {
  bool left = false;   // the text before ends with its `left`
  bool left2 = false;  // ... with its `left2` followed by its `left`
  bool right = false;  // the reading after the entry's starts with `right`
  // How many words of the context's bag the input's bag has too.
  uint32_t shared_words = 0;
};

// The strength policy (§5), the one place that decides how strongly an
// entry is pushed: the bonus added to the logits of the tokens of its
// surface (0: none) where its contexts match as `matches` (one per
// `entry.contexts`, in order) says.
// `model`: the model the output is decoded with (ZenzModel::identity), whose
// measured gaps are used; 0: none is.
double StrengthPolicy(const LearnedEntry& entry,
                      absl::Span<const ContextMatch> matches,
                      uint64_t model = 0);


// Whether `reading` (hiragana) is made of function words only (the closed
// list in learned_bias.cc): a right context that is does not count as a
// match (StrengthPolicy), and a correction leaves out such a run its two
// surfaces end with (zen/learning's DetectCorrections, zenz_learning.md
// §2). The one list of function words.
bool IsFunctionWordsOnly(absl::string_view reading);

// The width the user chose for a text the model writes for a reading
// (docs/design_doc/form_layer.md §6): the exit puts it on the output where
// the reading and the canonical text agree, and never pushes it into the
// decode.
struct LearnedForm {
  std::string reading;
  std::string text;  // canonical
  zen::form::FormRecord forms;
};

// The entries zenz decodes with (immutable, shared by the decodes).
class LearnedBias {
 public:
  explicit LearnedBias(std::vector<LearnedEntry> entries,
                       std::vector<LearnedForm> forms = {});

  // The widths the user chose for (reading, text), the most recent choice
  // if there are several; null: none (the widths of the settings).
  const zen::form::FormRecord* FormsOf(absl::string_view reading,
                                       absl::string_view text) const;
  // The texts (canonical) with their widths the user chose for `reading`
  // (null: none), the most recent last.
  const std::vector<std::pair<std::string, zen::form::FormRecord>>*
  FormsForReading(absl::string_view reading) const;
  bool has_forms() const { return !forms_.empty(); }

  const std::vector<LearnedEntry>& entries() const { return entries_; }
  bool empty() const { return entries_.empty(); }

  // A surface the output may go on with, and the bonus for its next token.
  struct Target {
    absl::string_view rest;  // the surface bytes not yet written
    double bonus;
  };

  // The state of one output (the greedy output or a beam) for `reading`
  // (the conversion's input). Its reading position is tracked; where an
  // entry's reading starts at a position the output can end at, the tokens
  // that write the entry's surface get its bonus (StrengthPolicy), until
  // the output has written that surface once (a forced entry: at each of
  // its starts); one the bias started (the
  // model would have written something else) is written to its end
  // (Forced). A triggered entry starts
  // only where zenz would write its original (the trigger): where the model's
  // most probable next token, before any bonus, is a prefix of the
  // original's bytes; once started, it goes on over its surface. Once
  // the surface is written, the
  // reading position is pinned to the end of the entry's reading (歩 for
  // あゆみ leaves no み for 美) and the next token gets the same bonus if it
  // writes the reading from there in kana. Copyable (beams are).
  class Tracker {
   public:
    // `left_context`: the text before the conversion (for the contexts).
    // `segments`: Mozc's conversion of `reading` (MozcSegment); none (no
    // conversion at hand): the user dictionary's words do not apply.
    // `model`: ZenzModel::identity of the model that decodes (0: none): the
    // gaps measured with it size the bonus (StrengthPolicy).
    Tracker(std::shared_ptr<const LearnedBias> bias, absl::string_view reading,
            absl::string_view left_context = "",
            absl::Span<const MozcSegment> segments = {}, uint64_t model = 0);
    // What the next token may continue, with its bonus. `top`: the bytes of
    // the model's most probable next token, before any bonus (empty if it
    // is the end of the output), for the trigger.
    std::vector<Target> Targets(absl::string_view top) const;
    // A token was output (its bytes; a character may take several tokens),
    // where the most probable one was `top` (as for Targets).
    void Append(absl::string_view piece, absl::string_view top);
    // Whether a token may follow: after a pin, only one the reading allows
    // from the pinned position (a token that does not complete a character
    // is allowed); else any.
    bool Fits(absl::string_view piece) const;
    bool pinned() const { return pinned_; }
    // Per character of the output so far: what the bias wrote it by (null:
    // the model's), in a learned surface (the model's most probable token, before any bonus,
    // was another than the one written: at the start of the surface or
    // further in; or it is a forced entry's), where the entry applied (its
    // context matched; a conflicted entry won). The confidence of such a
    // span is not the model's to judge (§6).
    const std::vector<AppliedRef>& Applied() const { return applied_chars_; }
    // The output's alignment to the reading, pinned (Fits is its CanAppend
    // after a pin).
    const ReadingPrefix& aligned() const { return aligned_; }
    // The rest of a surface the bias started: its first token was not the
    // model's own choice (the model's most probable token, before any
    // bonus, did not begin the surface). The output goes on only with
    // tokens that continue it, to its end (§6: no half-written 光る for
    // 光瑠). Else, where no surface is being written, the whole surface of
    // a forced entry (LearnedEntry::forced) that starts here: it is
    // written from its first token. Empty: none, the tokens are free.
    absl::string_view Forced() const;

   private:
    struct Match {
      int entry;
      size_t written;  // bytes of the surface written
      double bonus;
      size_t start;  // the reading position where the entry's reading starts
      size_t end;  // the reading position where the entry's reading ends
      bool forced = false;  // started by the bias (Forced)
    };
    // The matches under way and those that may start here, but for the
    // entries already written.
    std::vector<Match> Candidates(absl::string_view top) const;
    // Whether the output wrote the entry's surface: a forced entry's at
    // `start`, any other's anywhere (§6: until written; §7.5).
    bool Written(int entry, size_t start) const;
    // The unit `m` applies, for the output's characters it writes.
    AppliedRef AppliedOf(const Match& m) const;
    // The units made, by entry.
    mutable std::vector<std::pair<int, AppliedRef>> units_;

    struct Plan;  // per input: the entries starting at each reading position
    std::shared_ptr<const LearnedBias> bias_;
    std::shared_ptr<const Plan> plan_;
    ReadingPrefix aligned_;
    std::string partial_;  // bytes of a character not yet complete
    AppliedRef partial_applied_;  // what wrote the tokens of partial_
    std::vector<AppliedRef> applied_chars_;  // per character of the output
    bool pinned_ = false;
    // After a pin: the bonus for the kana of the reading from kana_from_.
    double kana_bonus_ = 0.0;
    size_t kana_from_ = 0;
    std::string text_;  // the left context and the output so far
    uint64_t model_ = 0;  // the model decoding (ZenzModel::identity)
    std::vector<Match> matches_;
    // The entries whose surface the output wrote, with where they started.
    std::vector<std::pair<int, size_t>> written_;
  };

 private:
  std::vector<LearnedEntry> entries_;
  absl::flat_hash_map<std::string,
                      std::vector<std::pair<std::string, zen::form::FormRecord>>>
      forms_;  // by reading
  // Per entry: the entries it conflicts with (same reading, one's surface
  // is the other's original: opposite or chained corrections).
  std::vector<std::vector<int>> conflicts_;
  // Per entry: its reading in hiragana code points.
  std::vector<std::vector<char32_t>> readings_;
  // The entries by the first character of their reading.
  std::unordered_map<char32_t, std::vector<int>> by_first_;
};

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_LEARNED_BIAS_H_
