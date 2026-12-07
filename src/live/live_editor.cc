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


#include "live/live_editor.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "base/util.h"

namespace mozc {
namespace live {
namespace {

size_t Len(const std::string& s) { return Util::CharsLen(s); }

std::string Sub(const std::string& s, size_t start, size_t length) {
  return std::string(Util::Utf8SubString(s, start, length));
}

std::string From(const std::string& s, size_t start) {
  return std::string(Util::Utf8SubString(s, start));
}

std::string JoinReadings(const std::vector<Span>& spans, size_t from = 0) {
  std::string out;
  for (size_t i = from; i < spans.size(); ++i) out += spans[i].reading;
  return out;
}

std::string JoinDisplays(const std::vector<Span>& spans, size_t from,
                         size_t to) {
  std::string out;
  for (size_t i = from; i < to && i < spans.size(); ++i) {
    out += spans[i].display;
  }
  return out;
}

// The number of characters at the end that `a` and `b` share.
size_t CommonSuffix(const std::vector<std::string>& a,
                    const std::vector<std::string>& b) {
  size_t n = 0;
  while (n < a.size() && n < b.size() &&
         a[a.size() - 1 - n] == b[b.size() - 1 - n]) {
    ++n;
  }
  return n;
}

// Machine-made runs shown as their reading are one block (no cuts inside
// kana that nothing converted).
void MergeKana(std::vector<Span>& spans) {
  std::vector<Span> merged;
  for (Span& span : spans) {
    const bool kana =
        span.origin == Origin::kMachine && span.display == span.reading;
    if (kana && !merged.empty() && merged.back().origin == Origin::kMachine &&
        merged.back().display == merged.back().reading) {
      merged.back().reading += span.reading;
      merged.back().display += span.display;
      merged.back().interim = merged.back().interim || span.interim;
      continue;
    }
    merged.push_back(std::move(span));
  }
  spans = std::move(merged);
}

}  // namespace

std::string LiveEditor::Reading() const { return JoinReadings(blocks_); }

std::string LiveEditor::Shown() const {
  return JoinDisplays(blocks_, 0, blocks_.size());
}

size_t LiveEditor::CutPosition() const {
  size_t pos = 0;
  for (size_t i = 0; i <= focus_ && i < blocks_.size(); ++i) {
    pos += Len(blocks_[i].reading);
  }
  return pos;
}

std::string LiveEditor::LeftOf(size_t index) const {
  // The blocks before as shown; the one being cut, as its reading (that is
  // how it is shown).
  std::string left = left_;
  for (size_t i = 0; i < index && i < blocks_.size(); ++i) {
    left += blocks_[i].display;
  }
  return left;
}

std::vector<Span> LiveEditor::SliceRest(const std::vector<Span>& old_rest,
                                        const std::string& reading) const {
  // What was shown stays where the reading did not change (its end); the
  // new part at the front is shown as its reading until converted.
  const std::vector<std::string> old_chars =
      Util::SplitStringToUtf8Chars(JoinReadings(old_rest));
  const std::vector<std::string> new_chars =
      Util::SplitStringToUtf8Chars(reading);
  const size_t common = CommonSuffix(old_chars, new_chars);
  std::vector<Span> kept;
  size_t covered = 0;  // characters at the end covered by kept spans
  auto it = old_rest.rbegin();
  for (; it != old_rest.rend(); ++it) {
    const size_t length = Len(it->reading);
    if (covered + length > common) break;
    kept.push_back(*it);
    covered += length;
  }
  // A span the cut runs through, fixed by the user (a candidate chosen):
  // its part after the cut stays fixed, as the reading's kana (the
  // candidate's characters do not align with the reading inside a kanji
  // run, so nothing else is shown there).
  if (it != old_rest.rend() && it->origin == Origin::kUser) {
    const size_t inside = common - covered;  // its characters in the rest
    if (inside > 0) {
      const std::string text = Sub(it->reading, Len(it->reading) - inside, inside);
      kept.push_back({text, text, Origin::kUser});
      covered += inside;
    }
  }
  std::reverse(kept.begin(), kept.end());
  std::vector<Span> rest;
  const size_t head = new_chars.size() - covered;
  if (head > 0) {
    const std::string front = Sub(reading, 0, head);
    rest.push_back({front, front, Origin::kMachine, /*interim=*/true});
  }
  rest.insert(rest.end(), kept.begin(), kept.end());
  MergeKana(rest);
  return rest;
}

namespace {

// What was shown before any change: `original` if it is of the reading of
// `shown`, else `shown`; not interim (the interim spans of Original() are
// the edited parts).
std::vector<Span> OriginalOf(const std::vector<Span>& shown,
                             std::vector<Span> original) {
  if (original.empty() || JoinReadings(original) != JoinReadings(shown)) {
    original = shown;
  }
  std::erase_if(original, [](const Span& s) { return s.reading.empty(); });
  for (Span& span : original) span.interim = false;
  return original;
}

}  // namespace

void LiveEditor::Start(std::vector<Span> shown, std::string left,
                       size_t cut, std::vector<Span> original) {
  Cancel();
  left_ = std::move(left);
  original_ = OriginalOf(shown, std::move(original));
  reference_ = shown;
  const std::string reading = JoinReadings(shown);
  const std::string before = Sub(reading, 0, cut);
  blocks_.clear();
  blocks_.push_back({before, before, Origin::kMachine});
  for (Span& span : SliceRest(shown, From(reading, cut))) {
    blocks_.push_back(std::move(span));
  }
  phase_ = Phase::kCutting;
  focus_ = 0;
  candidates_.clear();
  candidate_ = -1;
  ConvertRest();
}

void LiveEditor::StartMoving(std::vector<Span> shown, std::string left,
                             const int direction, std::vector<Span> original) {
  Cancel();
  left_ = std::move(left);
  original_ = OriginalOf(shown, std::move(original));
  reference_ = shown;
  blocks_ = std::move(shown);
  std::erase_if(blocks_, [](const Span& b) { return b.reading.empty(); });
  for (Span& block : blocks_) block.interim = false;  // as it was seen
  candidates_.clear();
  candidate_ = -1;
  if (blocks_.empty()) {
    phase_ = Phase::kNone;
    return;
  }
  phase_ = Phase::kMoving;
  focus_ = direction < 0 ? blocks_.size() - 1 : 0;
}

bool LiveEditor::RestReplaceable() const {
  for (size_t i = focus_ + 1; i < blocks_.size(); ++i) {
    if (blocks_[i].origin != Origin::kMachine && !IsVoice(blocks_[i])) {
      return false;
    }
  }
  return true;
}

void LiveEditor::ConvertRest() {
  const size_t rest = focus_ + 1;
  if (rest >= blocks_.size() || !RestReplaceable()) return;
  FillFromReference();
  // The voice blocks are shown as they are: converted around (V6).
  std::vector<FixedSpan> fixed;
  bool machine = false;
  size_t pos = 0;
  for (size_t i = rest; i < blocks_.size(); ++i) {
    if (IsVoice(blocks_[i])) {
      fixed.push_back({pos, blocks_[i].reading, blocks_[i].display});
    } else {
      machine = true;
    }
    pos += Len(blocks_[i].reading);
  }
  if (!machine) return;  // nothing to convert
  display_reading_ = JoinReadings(blocks_, rest);
  display_id_ = Ask(Request::kDisplay, LeftOf(rest), display_reading_,
                    std::move(fixed));
}

uint64_t LiveEditor::Ask(const Request::Kind kind, std::string left,
                         std::string reading, std::vector<FixedSpan> fixed,
                         const bool words_first) {
  Request request;
  request.id = ++next_id_;
  request.kind = kind;
  request.left = std::move(left);
  request.reading = std::move(reading);
  request.fixed = std::move(fixed);
  request.words_first = words_first;
  requests_.push_back(std::move(request));
  return next_id_;
}

std::optional<std::vector<Span>> LiveEditor::KeepVoice(
    const std::vector<Span>& spans) const {
  // The voice blocks after the focus, where they are in the rest.
  struct Voice {
    size_t begin, end;
    const Span* block;
  };
  std::vector<Voice> voice;
  size_t pos = 0;
  for (size_t i = focus_ + 1; i < blocks_.size(); ++i) {
    const size_t length = Len(blocks_[i].reading);
    if (IsVoice(blocks_[i])) voice.push_back({pos, pos + length, &blocks_[i]});
    pos += length;
  }
  if (voice.empty()) return spans;
  std::vector<Span> kept;
  size_t v = 0;
  size_t at = 0;
  for (const Span& span : spans) {
    const size_t begin = at;
    const size_t end = at + Len(span.reading);
    at = end;
    while (v < voice.size() && voice[v].end <= begin) ++v;
    if (v < voice.size() && begin < voice[v].end && end > voice[v].begin) {
      // Over a voice block: the block, as it is.
      if (begin < voice[v].begin || end > voice[v].end) return std::nullopt;
      if (begin == voice[v].begin) kept.push_back(*voice[v].block);
      continue;
    }
    kept.push_back(span);
  }
  return kept;
}

std::optional<std::string> LiveEditor::ShownBefore(const size_t index) const {
  if (index >= blocks_.size() || JoinReadings(reference_) != Reading()) {
    return std::nullopt;
  }
  size_t begin = 0;
  for (size_t i = 0; i < index; ++i) begin += Len(blocks_[i].reading);
  const size_t end = begin + Len(blocks_[index].reading);
  std::string shown;
  bool voice = false;
  size_t pos = 0;
  for (const Span& span : reference_) {
    const size_t b = pos;
    pos += Len(span.reading);
    if (pos <= begin || b >= end) continue;
    if (b < begin || pos > end) return std::nullopt;  // not exactly
    shown += span.display;
    voice = voice || IsVoice(span);
  }
  if (!voice || pos < end) return std::nullopt;
  return shown;
}

std::vector<Request> LiveEditor::TakeRequests() {
  std::vector<Request> taken = std::move(requests_);
  requests_.clear();
  return taken;
}

bool LiveEditor::HasInterimRest() const {
  if (!RestReplaceable()) return false;
  for (size_t i = focus_ + 1; i < blocks_.size(); ++i) {
    if (blocks_[i].interim) return true;
  }
  return false;
}

bool LiveEditor::OnDisplay(const uint64_t id, std::vector<Span> spans) {
  if (!active() || phase_ == Phase::kReviewing || spans.empty()) {
    return false;  // after Enter nothing is replaced
  }
  const size_t rest = focus_ + 1;
  if (rest >= blocks_.size()) return false;
  const std::string before = Shown();
  const std::string rest_reading = JoinReadings(blocks_, rest);
  if (id != display_id_ || JoinReadings(spans) != rest_reading ||
      display_reading_ != rest_reading) {
    // For something asked before (another cut, another context): only
    // where the reading ends the same, and still interim.
    ApproximateInterim(std::move(spans));
    return Shown() != before;
  }
  // The voice blocks stay as they are, whatever the result has there (V6).
  std::optional<std::vector<Span>> kept = KeepVoice(spans);
  if (!kept.has_value()) return false;
  spans = *std::move(kept);
  FillOriginal(spans);
  MergeKana(spans);
  if (phase_ == Phase::kCutting) {
    if (!RestReplaceable()) return false;
    UpdateReference(spans);
    blocks_.resize(rest);
    for (Span& span : spans) blocks_.push_back(std::move(span));
  } else {
    // Moving or choosing: what was seen stays; only interim blocks.
    ReplaceInterimWith(spans);
  }
  return Shown() != before;
}

void LiveEditor::AskCandidates(const bool choose, const int direction) {
  PendingCandidates pending;
  pending.block = focus_;
  pending.reading = blocks_[focus_].reading;
  pending.choose = choose;
  pending.direction = direction;
  pending.from_cutting = phase_ == Phase::kCutting;
  if (pending.from_cutting) {
    // A block made over voice blocks: what they showed first (Space does
    // not change it on its own, voice_segments.md §5 ⑥).
    pending.shown = ShownBefore(focus_);
  } else {
    pending.asr = blocks_[focus_].asr;
  }
  pending.id =
      Ask(Request::kCandidates, LeftOf(focus_), pending.reading, {},
          /*words_first=*/blocks_[focus_].origin == Origin::kWord);
  pending_candidates_ = std::move(pending);
}

void LiveEditor::OnCandidates(const uint64_t id,
                              std::vector<std::string> candidates) {
  if (!pending_candidates_.has_value() || pending_candidates_->id != id) {
    return;  // not waited for (any more)
  }
  const PendingCandidates pending = *std::move(pending_candidates_);
  pending_candidates_.reset();
  if (pending.block >= blocks_.size() ||
      blocks_[pending.block].reading != pending.reading) {
    return;  // the block changed meanwhile
  }
  Span& block = blocks_[pending.block];
  if (candidates.empty()) candidates.push_back(block.reading);
  // `value` the `index`th candidate (moved there if listed).
  auto put = [&candidates](const std::string& value, size_t index) {
    std::erase(candidates, value);
    candidates.insert(candidates.begin() + std::min(index, candidates.size()),
                      value);
  };
  if (pending.shown.has_value()) put(*pending.shown, 0);
  if (!pending.choose) {
    // Fixing the block left as its reading: its best candidate.
    block.display = candidates.front();
    block.origin = Origin::kUser;
    return;
  }
  if (phase_ != Phase::kChoosing || focus_ != pending.block) return;
  if (!pending.from_cutting) {
    // What is shown is the first candidate, as with Space under live
    // conversion (EngineConverter::PredictForLiveConversion), even if the
    // conversion did not find it; the cycle goes on from it. A voice
    // block's text as recognized is the second (one Space goes back to it,
    // voice_segments.md §5 ⑤).
    put(block.display, 0);
    if (!pending.asr.empty() && pending.asr != block.display) {
      put(pending.asr, 1);
    }
  }
  candidates_ = std::move(candidates);
  const int size = static_cast<int>(candidates_.size());
  if (pending.from_cutting) {
    candidate_ = pending.direction > 0 ? 0 : size - 1;
  } else {
    candidate_ = ((pending.direction) % size + size) % size;
  }
  block.display = candidates_[candidate_];
  block.origin = Origin::kUser;
  // The rest not converted yet: asked for after the chosen one.
  if (HasInterimRest()) ConvertRest();
}
void LiveEditor::FillFromReference() {
  if (reference_.empty() || JoinReadings(reference_) != Reading()) return;
  std::vector<Span> spans = reference_;
  for (Span& span : spans) {
    // Another context; but a voice block is as it was.
    if (!IsVoice(span)) span.interim = true;
  }
  ReplaceInterimWith(SliceRest(spans, JoinReadings(blocks_, focus_ + 1)));
}

void LiveEditor::UpdateReference(const std::vector<Span>& rest) {
  const std::string reading = Reading();
  if (JoinReadings(reference_) != reading) {
    reference_ = {{reading, reading, Origin::kMachine, true}};
  }
  // The reference's spans that end before the rest, then the rest.
  const size_t rest_start = Len(reading) - Len(JoinReadings(rest));
  std::vector<Span> updated;
  size_t pos = 0;
  for (const Span& span : reference_) {
    const size_t length = Len(span.reading);
    if (pos + length <= rest_start) {
      updated.push_back(span);
    } else if (pos < rest_start) {
      const std::string part = Sub(span.reading, 0, rest_start - pos);
      updated.push_back({part, part, Origin::kMachine, true});
    }
    pos += length;
  }
  updated.insert(updated.end(), rest.begin(), rest.end());
  reference_ = std::move(updated);
}

namespace {

// To cutting `focus`: the block is shown as its reading.
void ShowAsReading(Span& block) {
  block.display = block.reading;
  block.origin = Origin::kMachine;
  block.asr.clear();
}

}  // namespace

bool LiveEditor::MoveCut(const int direction, const bool repeat) {
  if (!active() || blocks_.empty()) return false;
  if (phase_ == Phase::kReviewing) focus_ = 0;
  if (phase_ != Phase::kCutting) {
    phase_ = Phase::kCutting;
    ShowAsReading(blocks_[focus_]);
    candidates_.clear();
    candidate_ = -1;
  }
  Span& block = blocks_[focus_];
  const std::vector<Span> old_rest(blocks_.begin() + focus_ + 1,
                                   blocks_.end());
  std::string rest = JoinReadings(old_rest);
  if (direction < 0) {
    if (!block.reading.empty()) {
      const size_t length = Len(block.reading);
      rest = From(block.reading, length - 1) + rest;
      block.reading = Sub(block.reading, 0, length - 1);
    } else if (repeat) {
      return true;  // stays at the start while held
    } else {
      block.reading += rest;  // wraps around to the end
      rest.clear();
    }
  } else {
    if (!rest.empty()) {
      block.reading += Sub(rest, 0, 1);
      rest = From(rest, 1);
    } else if (repeat) {
      return true;  // stays at the end while held
    } else {
      rest = block.reading;  // wraps around to the start
      block.reading.clear();
    }
  }
  block.display = block.reading;
  std::vector<Span> sliced = SliceRest(old_rest, rest);
  blocks_.resize(focus_ + 1);
  blocks_.insert(blocks_.end(), sliced.begin(), sliced.end());
  ConvertRest();
  return true;
}

bool LiveEditor::CutToStart() {
  if (!active() || blocks_.empty()) return false;
  MoveCut(-1, /*repeat=*/true);  // into cutting
  Span& block = blocks_[focus_];
  if (block.reading.empty()) return true;
  const std::vector<Span> old_rest(blocks_.begin() + focus_ + 1,
                                   blocks_.end());
  const std::string rest = block.reading + JoinReadings(old_rest);
  block.reading.clear();
  block.display.clear();
  std::vector<Span> sliced = SliceRest(old_rest, rest);
  blocks_.resize(focus_ + 1);
  blocks_.insert(blocks_.end(), sliced.begin(), sliced.end());
  ConvertRest();
  return true;
}

bool LiveEditor::CutToEnd() {
  if (!active() || blocks_.empty()) return false;
  MoveCut(+1, /*repeat=*/true);  // into cutting
  Span& block = blocks_[focus_];
  block.reading += JoinReadings(blocks_, focus_ + 1);
  block.display = block.reading;
  blocks_.resize(focus_ + 1);
  return true;
}

void LiveEditor::FixFocused() {
  if (phase_ == Phase::kCutting && !blocks_[focus_].reading.empty()) {
    // Left as its reading: fixed (with its best candidate when it comes).
    blocks_[focus_].origin = Origin::kUser;
    AskCandidates(/*choose=*/false, 1);
  }
}
bool LiveEditor::MoveBlock(const int direction, const bool repeat) {
  if (!active() || blocks_.empty()) return false;
  if (phase_ == Phase::kReviewing) {
    phase_ = Phase::kMoving;
    focus_ = 0;
    return true;
  }
  const bool leaving_cut = phase_ == Phase::kCutting;
  FixFocused();
  const int last = static_cast<int>(blocks_.size()) - 1;
  if (leaving_cut && blocks_[focus_].reading.empty()) {
    // The empty block before the rest: gone.
    blocks_.erase(blocks_.begin() + focus_);
    const int size = static_cast<int>(blocks_.size());
    if (direction < 0) {
      if (focus_ > 0) {
        --focus_;
      } else if (!repeat) {
        focus_ = size - 1;  // wraps around to the last
      }
    }
    if (focus_ >= size) focus_ = size - 1;
  } else if (direction > 0 && focus_ == last) {
    if (!repeat) focus_ = 0;  // wraps around to the first, a repeat stops
  } else if (direction < 0 && focus_ == 0) {
    if (!repeat) focus_ = last;  // wraps around to the last, a repeat stops
  } else {
    focus_ += direction > 0 ? 1 : -1;
  }
  phase_ = Phase::kMoving;
  candidates_.clear();
  candidate_ = -1;
  return true;
}

bool LiveEditor::Convert(const int direction) {
  if (!active() || blocks_.empty()) return false;
  if (phase_ == Phase::kReviewing) focus_ = 0;
  Span& block = blocks_[focus_];
  if (block.reading.empty()) return false;  // nothing before the cut
  if (phase_ != Phase::kChoosing || candidates_.empty()) {
    // The candidates are asked for; they come before the next event.
    AskCandidates(/*choose=*/true, direction);
    phase_ = Phase::kChoosing;
    return true;
  }
  const int size = static_cast<int>(candidates_.size());
  candidate_ = ((candidate_ + direction) % size + size) % size;
  block.display = candidates_[candidate_];
  block.origin = Origin::kUser;
  if (HasInterimRest()) ConvertRest();
  return true;
}

bool LiveEditor::Choose(const size_t index) {
  if (phase_ != Phase::kChoosing || index >= candidates_.size()) {
    return false;
  }
  Span& block = blocks_[focus_];
  candidate_ = static_cast<int>(index);
  block.display = candidates_[candidate_];
  block.origin = Origin::kUser;
  if (HasInterimRest()) ConvertRest();
  return true;
}
std::optional<size_t> LiveEditor::TransliterationTarget() const {
  if (!active() || blocks_.empty()) return std::nullopt;
  const size_t index = phase_ == Phase::kReviewing ? 0 : focus_;
  if (index >= blocks_.size() || blocks_[index].reading.empty()) {
    return std::nullopt;
  }
  return index;
}

bool LiveEditor::ShowTargetAs(std::string text) {
  const std::optional<size_t> target = TransliterationTarget();
  if (!target.has_value() || text.empty()) return false;
  focus_ = *target;
  Span& block = blocks_[focus_];
  block.display = std::move(text);
  block.origin = Origin::kUser;
  block.interim = false;
  // Nobody of the model's wrote it, and no learned surface did.
  block.writer.clear();
  block.applied.clear();
  // What was asked for this block (fixing it as it was left) must not come
  // back over it.
  pending_candidates_.reset();
  candidates_.clear();
  candidate_ = -1;
  phase_ = Phase::kMoving;
  if (HasInterimRest()) ConvertRest();
  return true;
}

bool LiveEditor::SetReading(const std::string& reading) {
  if (!active()) return false;
  if (reading.empty()) {
    Cancel();  // nothing left
    return false;
  }
  // The reference where the reading ends the same.
  reference_ = SliceRest(reference_, reading);
  if (phase_ == Phase::kReviewing) focus_ = 0;
  if (phase_ != Phase::kCutting) {
    phase_ = Phase::kCutting;
    ShowAsReading(blocks_[focus_]);
    candidates_.clear();
    candidate_ = -1;
  }
  const std::vector<std::string> old_chars =
      Util::SplitStringToUtf8Chars(Reading());
  const std::vector<std::string> new_chars =
      Util::SplitStringToUtf8Chars(reading);
  size_t prefix = 0;
  while (prefix < old_chars.size() && prefix < new_chars.size() &&
         old_chars[prefix] == new_chars[prefix]) {
    ++prefix;
  }
  size_t suffix = 0;
  while (suffix < old_chars.size() - prefix &&
         suffix < new_chars.size() - prefix &&
         old_chars[old_chars.size() - 1 - suffix] ==
             new_chars[new_chars.size() - 1 - suffix]) {
    ++suffix;
  }
  EditOriginal(prefix, old_chars.size() - suffix,
               Sub(reading, prefix, new_chars.size() - suffix - prefix));
  const size_t cut = CutPosition();
  const size_t old_end = old_chars.size() - suffix;  // of the changed part
  const bool insertion = old_end == prefix;
  if (prefix >= cut && !(insertion && prefix == cut)) {
    // After the cut (a deletion there): the rest.
    const std::vector<Span> old_rest(blocks_.begin() + focus_ + 1,
                                     blocks_.end());
    std::vector<Span> sliced = SliceRest(old_rest, From(reading, cut));
    blocks_.resize(focus_ + 1);
    blocks_.insert(blocks_.end(), sliced.begin(), sliced.end());
      ConvertRest();
    return true;
  }
  // At or before the cut: the block being cut takes the change, with the
  // blocks it reaches back into.
  size_t first = focus_;
  size_t start = cut - Len(blocks_[focus_].reading);
  while (first > 0 && prefix < start) {
    --first;
    start -= Len(blocks_[first].reading);
  }
  const int delta =
      static_cast<int>(new_chars.size()) - static_cast<int>(old_chars.size());
  // The cut moves with the change; a change reaching past it takes the
  // block up to the change's end.
  std::vector<Span> rest(blocks_.begin() + focus_ + 1, blocks_.end());
  size_t new_cut = static_cast<size_t>(static_cast<int>(cut) + delta);
  if (old_end > cut) {
    new_cut = static_cast<size_t>(static_cast<int>(old_end) + delta);
    rest = SliceRest(rest, From(reading, new_cut));
  }
  Span block;
  block.reading = Sub(reading, start, new_cut - start);
  block.display = block.reading;
  blocks_.resize(first);
  blocks_.push_back(std::move(block));
  blocks_.insert(blocks_.end(), rest.begin(), rest.end());
  focus_ = first;
  // Everything before the cut deleted: the cut stays at the start (a held
  // Backspace stops there instead of going on from the other end).
  ConvertRest();
  return true;
}

LiveEditor::Committed LiveEditor::Commit() {
  if (!active()) return {};
  size_t end = focus_ + 1;  // blocks [0, end) are committed
  if (phase_ == Phase::kReviewing) {
    end = blocks_.size();
  } else if (phase_ == Phase::kCutting && blocks_[focus_].reading.empty()) {
    // The cut before a block: what is before it; at the very start, all.
    end = focus_ == 0 ? blocks_.size() : focus_;
  }
  return CommitBlocks(end);
}

LiveEditor::Committed LiveEditor::CommitAll() {
  if (!active()) return {};
  return CommitBlocks(blocks_.size());
}

LiveEditor::Committed LiveEditor::CommitBlocks(const size_t end) {
  Committed committed;
  for (size_t i = 0; i < end; ++i) {
    committed.text += blocks_[i].display;
    committed.reading_chars += Len(blocks_[i].reading);
    committed.blocks.push_back(blocks_[i]);
  }
  for (size_t i = end; i < blocks_.size(); ++i) {
    if (blocks_[i].reading.empty()) continue;
    committed.following = blocks_[i].reading;
    break;
  }
  committed.original = original_;
  committed.original_offset = original_committed_;
  original_committed_ += committed.reading_chars;
  left_ += committed.text;
  blocks_.erase(blocks_.begin(), blocks_.begin() + end);
  reference_ = SliceRest(reference_, JoinReadings(blocks_));
  std::erase_if(blocks_, [](const Span& b) { return b.reading.empty(); });
  candidates_.clear();
  candidate_ = -1;
  focus_ = 0;
  phase_ = blocks_.empty() ? Phase::kNone : Phase::kReviewing;
  return committed;
}

void LiveEditor::Cancel() {
  phase_ = Phase::kNone;
  blocks_.clear();
  original_.clear();
  original_committed_ = 0;
  reference_.clear();
  candidates_.clear();
  candidate_ = -1;
  focus_ = 0;
  // Nothing waited for any more (results that still come are dropped).
  requests_.clear();
  pending_candidates_.reset();
  display_id_ = 0;
  display_reading_.clear();
}

void LiveEditor::EditOriginal(const size_t begin, const size_t end,
                              const std::string& inserted) {
  // In the characters of original_'s reading.
  const size_t b = original_committed_ + begin;
  const size_t e = original_committed_ + end;
  std::vector<Span> edited;
  // The spans the change touches become one, of their reading with the
  // change: what is before it in the first, after it in the last.
  std::string before, after;
  bool placed = false;
  auto place = [&] {
    if (placed) return;
    placed = true;
    const std::string reading = before + inserted + after;
    if (!reading.empty()) {
      edited.push_back({reading, reading, Origin::kMachine, /*interim=*/true});
    }
  };
  size_t pos = 0;
  for (Span& span : original_) {
    const size_t span_end = pos + Len(span.reading);
    const bool touched =
        b < e ? pos < e && span_end > b : pos < b && span_end > b;
    if (touched) {
      if (pos < b) before = Sub(span.reading, 0, b - pos);
      if (span_end > e) after = From(span.reading, e - pos);
    } else if (span_end <= b) {
      edited.push_back(std::move(span));
    } else {
      place();
      edited.push_back(std::move(span));
    }
    pos = span_end;
  }
  place();
  original_ = std::move(edited);
}

void LiveEditor::FillOriginal(const std::vector<Span>& spans) {
  // Where the rest starts in original_'s reading.
  const size_t rest =
      original_committed_ + Len(Reading()) - Len(JoinReadings(spans));
  std::vector<Span> filled;
  size_t pos = 0;
  for (Span& span : original_) {
    const size_t begin = pos;
    const size_t end = pos + Len(span.reading);
    pos = end;
    if (!span.interim || begin < rest) {
      filled.push_back(std::move(span));
      continue;
    }
    // The spans of the display that cover exactly its characters.
    size_t at = rest;
    size_t k = 0;
    while (k < spans.size() && at < begin) at += Len(spans[k++].reading);
    std::vector<Span> covering;
    if (at == begin) {
      while (k < spans.size() && at < end) {
        covering.push_back(spans[k]);
        at += Len(spans[k++].reading);
      }
    }
    if (covering.empty() || at != end) {
      filled.push_back(std::move(span));
      continue;
    }
    for (Span& c : covering) {
      c.interim = false;
      filled.push_back(std::move(c));
    }
  }
  original_ = std::move(filled);
}

void LiveEditor::ApproximateInterim(std::vector<Span> spans) {
  if (!HasInterimRest() || spans.empty()) return;
  for (Span& span : spans) {
    // Another context; nothing of it is a voice block.
    span.interim = true;
    span.origin = Origin::kMachine;
    span.asr.clear();
  }
  ReplaceInterimWith(SliceRest(spans, JoinReadings(blocks_, focus_ + 1)));
}
void LiveEditor::ReplaceInterimWith(const std::vector<Span>& spans) {
  const size_t rest = focus_ + 1;
  if (JoinReadings(spans) != JoinReadings(blocks_, rest)) return;
  // Each interim block by the spans that cover exactly its characters.
  std::vector<Span> replaced(blocks_.begin(), blocks_.begin() + rest);
  size_t s = 0, s_pos = 0;  // the next span and where it starts
  size_t pos = 0;
  for (size_t i = rest; i < blocks_.size(); ++i) {
    const size_t begin = pos;
    const size_t end = pos + Len(blocks_[i].reading);
    pos = end;
    while (s < spans.size() && s_pos < begin) {
      s_pos += Len(spans[s].reading);
      ++s;
    }
    if (!blocks_[i].interim || s_pos != begin) {
      replaced.push_back(blocks_[i]);
      continue;
    }
    std::vector<Span> covering;
    size_t t = s, t_pos = s_pos;
    while (t < spans.size() && t_pos < end) {
      covering.push_back(spans[t]);
      t_pos += Len(spans[t].reading);
      ++t;
    }
    if (t_pos != end) {
      replaced.push_back(blocks_[i]);  // the spans do not fit it
      continue;
    }
    replaced.insert(replaced.end(), covering.begin(), covering.end());
  }
  std::vector<Span> tail(replaced.begin() + rest, replaced.end());
  MergeKana(tail);
  replaced.resize(rest);
  replaced.insert(replaced.end(), tail.begin(), tail.end());
  blocks_ = std::move(replaced);
}

LiveEditor::View LiveEditor::GetView() const {
  View view;
  size_t pos = 0;
  for (size_t i = 0; i < blocks_.size(); ++i) {
    const Span& block = blocks_[i];
    const bool focused = i == focus_ && phase_ != Phase::kReviewing;
    if (focused) {
      // The cut after the block being cut; the focused block's end.
      view.cursor = pos + Len(block.display);
    }
    if (block.display.empty()) continue;
    view.segments.push_back({block.display, block.reading, focused});
    pos += Len(block.display);
  }
  if (phase_ == Phase::kReviewing) view.cursor = pos;
  if (phase_ == Phase::kChoosing) {
    view.candidates = candidates_;
    view.candidate = candidate_;
  }
  view.show_guide = phase_ == Phase::kCutting || phase_ == Phase::kChoosing ||
                    phase_ == Phase::kMoving ||
                    (phase_ == Phase::kReviewing && blocks_.size() > 1);
  return view;
}

std::string LiveEditor::CheckInvariants(const std::string& reading) const {
  if (!active()) return blocks_.empty() ? "" : "blocks while not active";
  if (blocks_.empty()) return "active without blocks";
  // R1: the readings are the composer's.
  if (Reading() != reading) {
    return absl::StrCat("R1: reading ", Reading(), " != ", reading);
  }
  // R6: the focus is a block; the block being cut is shown as its reading;
  // only it may be empty.
  if (focus_ >= blocks_.size()) return "R6: focus out of the blocks";
  for (size_t i = 0; i < blocks_.size(); ++i) {
    const bool cutting = phase_ == Phase::kCutting && i == focus_;
    if (blocks_[i].reading.empty() && !cutting) return "R6: an empty block";
    if (cutting && blocks_[i].display != blocks_[i].reading) {
      return "R6: the block being cut is not shown as its reading";
    }
  }
  if (phase_ == Phase::kChoosing && !pending_candidates_.has_value() &&
      (candidate_ < 0 || candidate_ >= static_cast<int>(candidates_.size()) ||
       candidates_[candidate_] != blocks_[focus_].display)) {
    return "R6: the chosen candidate is not shown";
  }
  return "";
}

}  // namespace live
}  // namespace mozc
