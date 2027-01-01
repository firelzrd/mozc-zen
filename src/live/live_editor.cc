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
#include "live/writing.h"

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

// Shown as its reading, the machine's.
void ShowAsReading(Span& block) {
  Span span;
  span.reading = block.reading;
  span.display = block.reading;
  block = std::move(span);
}

// The spans as one: their readings, displays and who wrote them.
Span Merged(const std::vector<Span>& spans) {
  Span merged;
  bool whole = true;  // all have a writer of every character
  for (const Span& span : spans) {
    merged.reading += span.reading;
    merged.display += span.display;
    whole = whole && span.writer.size() == Len(span.display) &&
            (span.applied.empty() || span.applied.size() == span.writer.size());
  }
  if (!whole) return merged;
  for (const Span& span : spans) {
    merged.writer.insert(merged.writer.end(), span.writer.begin(),
                         span.writer.end());
    merged.applied.insert(merged.applied.end(), span.applied.begin(),
                          span.applied.end());
    merged.applied.resize(merged.writer.size());
  }
  return merged;
}

// Displays asked for that are kept for when they come.
constexpr size_t kMaxAsked = 8;

}  // namespace

// What there is.

size_t LiveEditor::StartOf(const size_t index) const {
  size_t pos = 0;
  for (size_t i = 0; i < index && i < blocks_.size(); ++i) {
    pos += Len(blocks_[i].reading);
  }
  return pos;
}

size_t LiveEditor::CaretPosition() const {
  if (state_ == State::kSelecting) return StartOf(focus_ + 1);
  if (open_.has_value()) return StartOf(*open_ + 1);
  return StartOf(blocks_.size());
}

size_t LiveEditor::AfterFixed() const {
  size_t after = blocks_.size();
  while (after > 0 && blocks_[after - 1].origin != Origin::kUser) --after;
  return after;
}

bool LiveEditor::HasFixed() const { return AfterFixed() > 0; }

bool LiveEditor::NeededForComposing() const {
  return state_ == State::kComposing &&
         (open_.has_value() || held_ || HasFixed());
}

std::string LiveEditor::LeftOf(const size_t index) const {
  return left_ + JoinDisplays(blocks_, 0, index);
}

std::vector<Span> LiveEditor::SliceRest(const std::vector<Span>& old_rest,
                                        const std::string& reading) const {
  const std::vector<std::string> old_chars =
      Util::SplitStringToUtf8Chars(JoinReadings(old_rest));
  const std::vector<std::string> new_chars =
      Util::SplitStringToUtf8Chars(reading);
  const size_t common = CommonSuffix(old_chars, new_chars);
  std::vector<Span> kept;
  size_t covered = 0;  // characters at the end covered by kept spans
  for (auto it = old_rest.rbegin(); it != old_rest.rend(); ++it) {
    const size_t length = Len(it->reading);
    if (covered + length > common) break;
    kept.push_back(*it);
    covered += length;
  }
  std::reverse(kept.begin(), kept.end());
  std::vector<Span> rest;
  const size_t head = new_chars.size() - covered;
  if (head > 0) {
    const std::string front = Sub(reading, 0, head);
    rest.push_back({front, front, Origin::kMachine, /*interim=*/true});
  }
  rest.insert(rest.end(), kept.begin(), kept.end());
  return rest;
}

void LiveEditor::Start(std::vector<Span> shown, std::string left,
                       std::vector<Span> original) {
  Cancel();
  std::erase_if(shown, [](const Span& b) { return b.reading.empty(); });
  if (shown.empty()) return;
  left_ = std::move(left);
  original_ = OriginalOf(shown, std::move(original));
  for (Span& block : shown) block.interim = false;  // as it was seen
  reference_ = shown;
  blocks_ = std::move(shown);
  state_ = State::kComposing;
  held_ = true;
}

void LiveEditor::Cancel() {
  state_ = State::kNone;
  blocks_.clear();
  focus_ = 0;
  menu_.reset();
  open_.reset();
  typed_ = held_ = resized_ = false;
  pending_ = 0;
  original_.clear();
  original_committed_ = 0;
  reference_.clear();
  // Nothing waited for any more (results that still come are dropped).
  requests_.clear();
  asked_.clear();
  latest_id_ = 0;
}

// Conversions.

std::vector<Request> LiveEditor::TakeRequests() {
  std::vector<Request> taken = std::move(requests_);
  requests_.clear();
  return taken;
}

uint64_t LiveEditor::Ask(const Request::Kind kind, std::string left,
                         std::string reading) {
  Request request;
  request.id = ++next_id_;
  request.kind = kind;
  request.left = std::move(left);
  request.reading = std::move(reading);
  requests_.push_back(std::move(request));
  return next_id_;
}

bool LiveEditor::Replaceable(const size_t index, const bool latest) const {
  const Span& block = blocks_[index];
  if (block.origin != Origin::kMachine || block.alone || open_ == index) {
    return false;
  }
  if (pending_ > 0 && index + 1 == blocks_.size()) return false;
  if (state_ == State::kSelecting && menu_.has_value() && index == focus_) {
    return false;
  }
  if (block.interim) return true;
  if (!latest) return false;
  if (state_ == State::kSelecting) return !menu_.has_value() && index > focus_;
  return typed_ && index >= AfterFixed();
}

void LiveEditor::AskNext() {
  if (!active() || held_) return;
  auto asked = [this](const size_t start, const std::string& reading,
                      const bool block) {
    latest_id_ = next_id_;
    asked_.push_back({next_id_, start, reading, block});
    if (asked_.size() > kMaxAsked) asked_.erase(asked_.begin());
  };
  for (size_t i = 0; i < blocks_.size(); ++i) {
    if (!blocks_[i].alone) continue;
    if (menu_.has_value() && i == focus_) continue;
    Ask(Request::kBlock, LeftOf(i), blocks_[i].reading);
    asked(StartOf(i), blocks_[i].reading, true);
    return;  // the rest when it has come (its context)
  }
  const size_t end = blocks_.size() - (pending_ > 0 ? 1 : 0);
  size_t from = end;
  if (state_ == State::kSelecting) {
    if (resized_ && !menu_.has_value()) from = focus_ + 1;
  } else if (typed_) {
    from = AfterFixed();
  }
  bool any = false;
  for (size_t i = 0; i < end; ++i) {
    if (!Replaceable(i, /*latest=*/true)) continue;
    if (i < from && !blocks_[i].interim) continue;
    any = true;
    from = std::min(from, i);
  }
  if (!any) return;
  // What stays is converted around (voice blocks: V6).
  std::vector<FixedSpan> fixed;
  std::string reading;
  size_t pos = 0;
  for (size_t i = from; i < end; ++i) {
    if (!Replaceable(i, /*latest=*/true)) {
      fixed.push_back({pos, blocks_[i].reading, blocks_[i].display});
    }
    reading += blocks_[i].reading;
    pos += Len(blocks_[i].reading);
  }
  Ask(Request::kDisplay, LeftOf(from), reading);
  requests_.back().fixed = std::move(fixed);
  asked(StartOf(from), reading, false);
}

void LiveEditor::Replace(const size_t start, const std::vector<Span>& spans,
                         const bool latest) {
  const size_t end = start + Len(JoinReadings(spans));
  // The block selected (or open), found again after.
  const bool selecting = state_ == State::kSelecting;
  const size_t at = selecting ? focus_ : open_.value_or(0);
  size_t new_at = at;
  std::vector<Span> replaced;
  size_t pos = 0;
  size_t i = 0;
  while (i < blocks_.size()) {
    size_t j = i;
    size_t run_end = pos;
    while (j < blocks_.size() && run_end >= start &&
           run_end + Len(blocks_[j].reading) <= end &&
           Replaceable(j, latest)) {
      run_end += Len(blocks_[j].reading);
      ++j;
    }
    if (j == i) {
      if (i == at) new_at = replaced.size();
      pos += Len(blocks_[i].reading);
      replaced.push_back(blocks_[i++]);
      continue;
    }
    // A run [i, j) of them, the spans that cover exactly it; where they do
    // not, each block by its own.
    auto covering = [&](const size_t b, const size_t e) {
      std::vector<Span> out;
      size_t s = start;
      for (const Span& span : spans) {
        const size_t s_end = s + Len(span.reading);
        if (s >= b && s_end <= e) {
          out.push_back(span);
        } else if (s < e && s_end > b) {
          return std::vector<Span>();  // over an edge
        }
        s = s_end;
      }
      return out;
    };
    auto put = [&](const size_t first, const size_t last, const size_t b,
                   std::vector<Span> by) {
      for (Span& span : by) {
        if (span.origin == Origin::kMachine) span.interim = !latest;
        span.alone = false;
      }
      MergeKana(by);
      if (at >= first && at < last) {
        // The block now covering where the one selected starts.
        const size_t focus_start = StartOf(at);
        size_t p = b;
        for (size_t k = 0; k < by.size(); ++k) {
          if (p <= focus_start) new_at = replaced.size() + k;
          p += Len(by[k].reading);
        }
      }
      replaced.insert(replaced.end(), by.begin(), by.end());
    };
    std::vector<Span> whole = covering(pos, run_end);
    if (!whole.empty()) {
      put(i, j, pos, std::move(whole));
      pos = run_end;
      i = j;
      continue;
    }
    for (; i < j; ++i) {
      const size_t block_end = pos + Len(blocks_[i].reading);
      std::vector<Span> own = covering(pos, block_end);
      if (own.empty()) {
        if (i == at) new_at = replaced.size();
        replaced.push_back(blocks_[i]);
      } else {
        put(i, i + 1, pos, std::move(own));
      }
      pos = block_end;
    }
  }
  blocks_ = std::move(replaced);
  if (selecting) {
    focus_ = new_at;
  } else if (open_.has_value()) {
    open_ = new_at;
  }
}

bool LiveEditor::OnDisplay(const uint64_t id, std::vector<Span> spans) {
  const auto it = std::find_if(asked_.begin(), asked_.end(),
                               [id](const Asked& a) { return a.id == id; });
  if (it == asked_.end()) return false;
  const Asked asked = *it;
  asked_.erase(it);
  if (!active() || held_ || spans.empty() ||
      JoinReadings(spans) != asked.reading) {
    return false;
  }
  const std::string before = Shown();
  const bool latest = id == latest_id_;
  if (asked.block) {
    size_t index = 0;
    while (index < blocks_.size() && StartOf(index) < asked.start) ++index;
    if (index >= blocks_.size() || StartOf(index) != asked.start ||
        !blocks_[index].alone || blocks_[index].reading != asked.reading) {
      return false;  // the block changed meanwhile
    }
    FillOriginal(asked.start, spans, /*typed=*/false);
    Span& block = blocks_[index];
    Span merged = Merged(spans);
    // Where the model is unsure (kana), the quick conversion stays: a
    // conversion was asked for.
    if (merged.display != merged.reading) {
      block.display = std::move(merged.display);
      block.writer = std::move(merged.writer);
      block.applied = std::move(merged.applied);
    }
    block.interim = block.alone = false;
    if (latest) AskNext();
    return Shown() != before;
  }
  const size_t end = StartOf(blocks_.size()) - pending_;
  const std::string now =
      asked.start <= end ? Sub(Reading(), asked.start, end - asked.start) : "";
  if (latest && now == asked.reading) {
    FillOriginal(asked.start, spans, typed_);
    Replace(asked.start, spans, /*latest=*/true);
    return Shown() != before;
  }
  // For something asked before: only interim blocks, still interim, where
  // the reading is the same: from where it started (typed on since), or at
  // the end (resized since).
  if (now.starts_with(asked.reading)) {
    // The interim block typed on is cut where these end.
    const size_t cut = asked.start + Len(asked.reading);
    for (size_t i = 0; i < blocks_.size(); ++i) {
      const size_t b = StartOf(i);
      const size_t length = Len(blocks_[i].reading);
      if (b >= cut || b + length <= cut) continue;
      if (blocks_[i].display == blocks_[i].reading && Replaceable(i, false) &&
          !(state_ == State::kSelecting && i == focus_)) {
        Span rest = blocks_[i];
        rest.reading = From(blocks_[i].reading, cut - b);
        rest.display = rest.reading;
        blocks_[i].reading = Sub(blocks_[i].reading, 0, cut - b);
        blocks_[i].display = blocks_[i].reading;
        blocks_.insert(blocks_.begin() + i + 1, std::move(rest));
        if (state_ == State::kSelecting && focus_ > i) ++focus_;
        if (open_.has_value() && *open_ > i) ++*open_;
      }
      break;
    }
    Replace(asked.start, spans, /*latest=*/false);
    return Shown() != before;
  }
  size_t first = 0;
  while (first < blocks_.size() && !Replaceable(first, false)) ++first;
  if (first >= blocks_.size() || pending_ > 0) return false;
  const size_t from = StartOf(first);
  Replace(from, SliceRest(spans, From(Reading(), from)), /*latest=*/false);
  return Shown() != before;
}

void LiveEditor::OnQuick(const uint64_t id, const std::string& display) {
  const auto it = std::find_if(asked_.begin(), asked_.end(),
                               [id](const Asked& a) { return a.id == id; });
  if (it == asked_.end() || display.empty()) return;
  for (size_t i = 0; i < blocks_.size(); ++i) {
    if (StartOf(i) == it->start && blocks_[i].alone &&
        blocks_[i].reading == it->reading) {
      blocks_[i].display = display;
      return;
    }
  }
}

void LiveEditor::FillOriginal(const size_t start,
                              const std::vector<Span>& spans,
                              const bool typed) {
  const size_t from = original_committed_ + start;
  const size_t to = from + Len(JoinReadings(spans));
  std::vector<Span> filled;
  size_t pos = 0;
  bool put = false;
  for (Span& span : original_) {
    const size_t begin = pos;
    const size_t end = pos + Len(span.reading);
    pos = end;
    if (typed) {
      // Typed text was shown as this display, all of it.
      if (end <= from || begin >= to) {
        filled.push_back(std::move(span));
        continue;
      }
      if (begin < from) {
        const std::string part = Sub(span.reading, 0, from - begin);
        filled.push_back({part, part, Origin::kMachine, /*interim=*/true});
      }
      if (!put) {
        for (const Span& s : spans) {
          filled.push_back(s);
          filled.back().interim = false;
        }
        put = true;
      }
      if (end > to) {
        const std::string part = From(span.reading, to - begin);
        filled.push_back({part, part, Origin::kMachine, /*interim=*/true});
      }
      continue;
    }
    if (!span.interim || begin < from || end > to) {
      filled.push_back(std::move(span));
      continue;
    }
    // The spans of the display that cover exactly its characters.
    size_t at = from;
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

// Selecting.

void LiveEditor::ToSelecting(const size_t focus) {
  if (state_ != State::kSelecting) reference_ = blocks_;
  state_ = State::kSelecting;
  focus_ = focus;
  open_.reset();
  typed_ = held_ = resized_ = false;
}

void LiveEditor::CloseMenu(const bool keep) {
  if (!menu_.has_value()) return;
  const Menu menu = *std::move(menu_);
  menu_.reset();
  if (keep || menu.before.empty()) return;
  blocks_.erase(blocks_.begin() + focus_);
  blocks_.insert(blocks_.begin() + focus_, menu.before.begin(),
                 menu.before.end());
}

size_t LiveEditor::CloseOpen(bool* gone) {
  const size_t index = *open_;
  open_.reset();
  *gone = blocks_[index].reading.empty();
  if (*gone) {
    blocks_.erase(blocks_.begin() + index);
  } else {
    blocks_[index].interim = blocks_[index].alone = true;
  }
  held_ = false;
  return index;
}

bool LiveEditor::MoveFocus(const int direction, const bool repeat) {
  if (!active() || blocks_.empty()) return false;
  size_t at = 0;
  if (state_ == State::kSelecting) {
    CloseMenu(/*keep=*/true);
    at = focus_;
  } else if (!open_.has_value()) {
    // The phrases as they were seen: the last, or the first.
    ToSelecting(direction < 0 ? blocks_.size() - 1 : 0);
    AskNext();
    return true;
  } else {
    bool gone = false;
    at = CloseOpen(&gone);
    if (blocks_.empty()) {
      Cancel();
      return false;
    }
    if (gone && direction > 0) {
      // The block after the caret.
      if (at == blocks_.size()) at = repeat ? at - 1 : 0;
      ToSelecting(at);
      AskNext();
      return true;
    }
  }
  const size_t last = blocks_.size() - 1;
  if (direction > 0) {
    at = at < last ? at + 1 : (repeat ? last : 0);
  } else {
    at = at > 0 ? at - 1 : (repeat ? 0 : last);
  }
  ToSelecting(at);
  AskNext();
  return true;
}

bool LiveEditor::FocusFirst() {
  if (!active() || blocks_.empty()) return false;
  CloseMenu(/*keep=*/true);
  bool gone = false;
  if (open_.has_value()) CloseOpen(&gone);
  if (blocks_.empty()) return false;
  ToSelecting(0);
  AskNext();
  return true;
}

bool LiveEditor::FocusLast() {
  if (!FocusFirst()) return false;
  focus_ = blocks_.size() - 1;
  return true;
}

void LiveEditor::ShowResized() {
  Span& block = blocks_[focus_];
  Span shown;
  shown.reading = block.reading;
  shown.origin = Origin::kUser;
  // What was shown for exactly this reading.
  if (JoinReadings(reference_) == Reading()) {
    const size_t begin = StartOf(focus_);
    const size_t end = begin + Len(block.reading);
    std::vector<Span> covering;
    size_t pos = 0;
    bool exact = true;
    for (const Span& span : reference_) {
      const size_t b = pos;
      pos += Len(span.reading);
      if (pos <= begin || b >= end) continue;
      exact = exact && b >= begin && pos <= end && !span.interim;
      covering.push_back(span);
    }
    if (exact && covering.size() == 1) {
      block = covering.front();  // one of the phrases again, as it was
      return;
    }
    if (exact && !covering.empty()) {
      Span merged = Merged(covering);
      merged.origin = Origin::kUser;
      block = std::move(merged);
      return;
    }
  }
  shown.display = shown.reading;
  shown.interim = shown.alone = true;
  block = std::move(shown);
}

bool LiveEditor::Resize(const int direction, const bool repeat,
                        const bool whole) {
  if (!active() || blocks_.empty()) return false;
  bool entered = false;
  if (at_end()) {
    const size_t first = direction < 0 && !whole ? AfterFixed() : 0;
    if (first < blocks_.size()) {
      // All of it as one block.
      ToSelecting(first);
      const std::vector<Span> old(blocks_.begin() + first, blocks_.end());
      const std::string all = JoinReadings(old);
      const size_t length =
          direction < 0 ? std::max<size_t>(Len(all), 2) - 1 : 1;
      blocks_.resize(first);
      blocks_.push_back({Sub(all, 0, length), ""});
      if (length < Len(all)) {
        for (Span& span : SliceRest(old, From(all, length))) {
          blocks_.push_back(std::move(span));
        }
      }
      entered = true;
    } else {
      ToSelecting(blocks_.size() - 1);
    }
  } else if (open_.has_value()) {
    const size_t index = *open_;
    if (blocks_[index].reading.empty() &&
        (index + 1 == blocks_.size() || (direction < 0 && repeat))) {
      return true;  // nothing to take, or a repeat at the edge
    }
    blocks_[index].interim = true;  // to be converted, whatever its length
    ToSelecting(index);
  }
  CloseMenu(/*keep=*/true);
  if (!entered) {
    Span& block = blocks_[focus_];
    const std::vector<Span> old_rest(blocks_.begin() + focus_ + 1,
                                     blocks_.end());
    const size_t length = Len(block.reading);
    const std::string all = block.reading + JoinReadings(old_rest);
    const size_t total = Len(all);
    size_t now = length;
    if (direction < 0) {
      now = length > 1 ? length - 1 : (repeat ? length : total);
    } else {
      now = length < total ? length + 1 : (repeat ? length : 1);
    }
    if (now == length && !block.interim) return true;
    block.reading = Sub(all, 0, now);
    std::vector<Span> rest;
    if (now < total) rest = SliceRest(old_rest, From(all, now));
    blocks_.resize(focus_ + 1);
    blocks_.insert(blocks_.end(), rest.begin(), rest.end());
  }
  pending_ = 0;
  resized_ = true;
  ShowResized();
  // What is given back, as it was shown where the reference has it.
  if (JoinReadings(reference_) == Reading()) {
    const size_t from = StartOf(focus_ + 1);
    if (from < StartOf(blocks_.size())) {
      Replace(from, SliceRest(reference_, From(Reading(), from)),
              /*latest=*/false);
    }
  }
  AskNext();
  return true;
}

void LiveEditor::AskCandidates(const int direction) {
  Span& block = blocks_[focus_];
  if (!menu_.has_value()) {
    menu_ = Menu();
    menu_->before = {block};
  }
  menu_->direction = direction;
  menu_->id = Ask(Request::kCandidates, LeftOf(focus_), block.reading);
  requests_.back().words_first = block.origin == Origin::kWord;
}

bool LiveEditor::Convert(const int direction) {
  if (!active() || blocks_.empty()) return false;
  if (open_.has_value()) {
    // What was edited is converted, and selected.
    bool gone = false;
    size_t index = CloseOpen(&gone);
    if (blocks_.empty()) {
      Cancel();
      return false;
    }
    ToSelecting(std::min(index, blocks_.size() - 1));
    AskNext();
    return true;
  }
  if (state_ == State::kComposing) {
    // What is after the last block fixed (a voice block too), as one.
    const size_t end = blocks_.size() - (pending_ > 0 ? 1 : 0);
    size_t first = end;
    while (first > 0 && blocks_[first - 1].origin == Origin::kMachine) --first;
    if (end == 0) return false;
    ToSelecting(first < end ? first : end - 1);
    if (first + 1 < end) {
      Menu menu;
      menu.before.assign(blocks_.begin() + first, blocks_.begin() + end);
      blocks_[first] = Merged(menu.before);
      blocks_.erase(blocks_.begin() + first + 1, blocks_.begin() + end);
      menu_ = std::move(menu);
    }
    AskCandidates(direction);
    return true;
  }
  if (!menu_.has_value() || menu_->candidates.empty()) {
    AskCandidates(direction);
    return true;
  }
  const int size = static_cast<int>(menu_->candidates.size());
  Put(((menu_->index + direction) % size + size) % size);
  return true;
}

void LiveEditor::OnCandidates(const uint64_t id,
                              std::vector<std::string> candidates) {
  if (!menu_.has_value() || menu_->id != id) return;  // not waited for
  const Span& block = blocks_[focus_];
  // A writing is listed once (candidate_lists.md §8, L3): the first of
  // those that look the same.
  for (size_t i = 0; i < candidates.size(); ++i) {
    for (size_t j = candidates.size(); j-- > i + 1;) {
      if (SameWriting(candidates[i], candidates[j])) {
        candidates.erase(candidates.begin() + j);
      }
    }
  }
  // `value` the `index`th candidate (moved there if listed, as it is or
  // looking the same).
  auto put = [&candidates](const std::string& value, size_t index) {
    std::erase_if(candidates, [&value](const std::string& c) {
      return SameWriting(c, value);
    });
    candidates.insert(candidates.begin() + std::min(index, candidates.size()),
                      value);
  };
  // What is shown is the first candidate, as with Space under live
  // conversion (EngineConverter::PredictForLiveConversion), even if the
  // conversion did not find it; the cycle goes on from it. A voice block's
  // text as recognized is the second (one Space goes back to it,
  // voice_segments.md §5 ⑤).
  put(block.display, 0);
  if (!block.asr.empty() && !SameWriting(block.asr, block.display)) {
    put(block.asr, 1);
  }
  menu_->candidates = std::move(candidates);
  const int size = static_cast<int>(menu_->candidates.size());
  Put((menu_->direction % size + size) % size);
}

void LiveEditor::Put(const int index) {
  menu_->index = index;
  Span& block = blocks_[focus_];
  block.display = menu_->candidates[index];
  block.origin = Origin::kUser;
  block.interim = block.alone = false;
  block.writer.clear();
  block.applied.clear();
  // The rest not converted yet: asked for after the chosen one.
  for (const Span& b : blocks_) {
    if (b.interim) {
      AskNext();
      return;
    }
  }
}

bool LiveEditor::Choose(const size_t index) {
  if (!menu_.has_value() || index >= menu_->candidates.size()) return false;
  Put(static_cast<int>(index));
  return true;
}

std::optional<size_t> LiveEditor::TransliterationTarget() const {
  if (state_ == State::kSelecting) return focus_;
  if (open_.has_value() && !blocks_[*open_].reading.empty()) return open_;
  return std::nullopt;
}

bool LiveEditor::ShowTargetAs(std::string text) {
  const std::optional<size_t> target = TransliterationTarget();
  if (!target.has_value() || text.empty()) return false;
  ToSelecting(*target);
  menu_.reset();
  Span& block = blocks_[focus_];
  block.display = std::move(text);
  block.origin = Origin::kUser;
  block.interim = block.alone = false;
  // Nobody of the model's wrote it, and no learned surface did.
  block.writer.clear();
  block.applied.clear();
  AskNext();
  return true;
}

// Composing.

bool LiveEditor::ComposeAtEnd() {
  if (!active()) return false;
  CloseMenu(/*keep=*/true);
  if (open_.has_value()) return CaretToEnd();
  state_ = State::kComposing;
  return true;
}

bool LiveEditor::Return() {
  if (state_ != State::kSelecting) return false;
  CloseMenu(/*keep=*/false);
  state_ = State::kComposing;
  typed_ = resized_ = false;
  held_ = true;
  return true;
}

bool LiveEditor::OpenAtEdge() {
  if (state_ != State::kSelecting) return false;
  menu_.reset();
  ShowAsReading(blocks_[focus_]);
  state_ = State::kComposing;
  open_ = focus_;
  typed_ = held_ = resized_ = false;
  return true;
}

bool LiveEditor::CaretToStart() {
  if (!active()) return false;
  if (open_ == 0 && blocks_[0].reading.empty()) return true;
  CloseMenu(/*keep=*/true);
  bool gone = false;
  if (open_.has_value()) CloseOpen(&gone);
  if (blocks_.empty()) {
    Cancel();
    return false;
  }
  blocks_.insert(blocks_.begin(), Span());
  open_ = 0;
  state_ = State::kComposing;
  typed_ = held_ = resized_ = false;
  AskNext();
  return true;
}

bool LiveEditor::CaretToEnd() {
  if (state_ != State::kComposing) return false;
  if (!open_.has_value()) return true;
  bool gone = false;
  CloseOpen(&gone);
  if (blocks_.empty()) {
    Cancel();
    return false;
  }
  typed_ = false;
  // Back at the end, as with Return: what is shown stays until the next
  // edit (the block edited is converted by itself).
  held_ = true;
  AskNext();
  return true;
}

void LiveEditor::EditOriginalTo(const std::string& reading) {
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
}

bool LiveEditor::SetReading(const std::string& reading, const size_t caret,
                            const size_t pending) {
  if (state_ != State::kComposing) return false;
  if (reading.empty()) {
    Cancel();  // nothing left
    return false;
  }
  if (reading == Reading() && pending == pending_) return true;
  EditOriginalTo(reading);
  held_ = false;
  if (!open_.has_value()) {
    // At the end: the blocks before the change stay.
    if (pending_ > 0) blocks_.pop_back();
    pending_ = 0;
    const size_t length = Len(reading);
    const size_t typed_end = length - std::min(pending, length);
    size_t covered = 0;
    size_t keep = 0;
    while (keep < blocks_.size()) {
      const std::string& part = blocks_[keep].reading;
      const size_t end = covered + Len(part);
      if (end > typed_end || Sub(reading, covered, Len(part)) != part) break;
      covered = end;
      ++keep;
    }
    blocks_.resize(keep);
    if (covered < typed_end) {
      const std::string added = Sub(reading, covered, typed_end - covered);
      if (!blocks_.empty() && blocks_.back().interim &&
          !blocks_.back().alone && blocks_.back().origin == Origin::kMachine &&
          blocks_.back().display == blocks_.back().reading) {
        blocks_.back().reading += added;
        blocks_.back().display += added;
      } else {
        blocks_.push_back({added, added, Origin::kMachine, /*interim=*/true});
      }
    }
    if (typed_end < length) {
      const std::string romaji = From(reading, typed_end);
      blocks_.push_back({romaji, romaji, Origin::kMachine, /*interim=*/true});
      pending_ = length - typed_end;
    }
    typed_ = true;
    AskNext();
    return true;
  }
  // In the open block, which takes the blocks the change reaches back into.
  size_t first = *open_;
  size_t start = StartOf(first);
  while (first > 0 && caret < start) {
    --first;
    start -= Len(blocks_[first].reading);
  }
  const std::vector<Span> old_rest(blocks_.begin() + *open_ + 1,
                                   blocks_.end());
  std::vector<Span> rest;
  if (caret < Len(reading)) rest = SliceRest(old_rest, From(reading, caret));
  Span block;
  block.reading = Sub(reading, start, caret - start);
  block.display = block.reading;
  pending_ = 0;
  blocks_.resize(first);
  blocks_.push_back(std::move(block));
  blocks_.insert(blocks_.end(), rest.begin(), rest.end());
  open_ = first;
  AskNext();
  return true;
}

bool LiveEditor::Append(std::vector<Span> spans) {
  if (!active()) return false;
  CloseMenu(/*keep=*/true);
  if (open_.has_value() && !CaretToEnd()) return false;
  state_ = State::kComposing;
  if (pending_ > 0) blocks_.back().interim = false;  // as it was left
  pending_ = 0;
  resized_ = held_ = false;
  for (Span& span : spans) {
    original_.push_back(span);
    blocks_.push_back(std::move(span));
  }
  typed_ = true;
  AskNext();
  return true;
}

// Committing.

LiveEditor::Committed LiveEditor::Commit() {
  if (!active()) return {};
  return CommitBlocks(state_ == State::kSelecting ? focus_ + 1
                                                  : blocks_.size());
}

LiveEditor::Committed LiveEditor::CommitAll() {
  if (!active()) return {};
  return CommitBlocks(blocks_.size());
}

LiveEditor::Committed LiveEditor::CommitFirst(const size_t count) {
  if (!at_end() || count == 0 || count >= blocks_.size()) return {};
  const std::vector<Asked> asked = asked_;
  const bool typed = typed_;
  Committed committed = CommitBlocks(count);
  // Still composing: what was asked for after it still comes.
  for (const Asked& a : asked) {
    if (a.start < committed.reading_chars) continue;
    asked_.push_back(a);
    asked_.back().start -= committed.reading_chars;
  }
  typed_ = typed;
  held_ = false;
  AskNext();
  return committed;
}

LiveEditor::Committed LiveEditor::CommitBlocks(const size_t end) {
  Committed committed;
  for (size_t i = 0; i < end; ++i) {
    committed.text += blocks_[i].display;
    committed.reading_chars += Len(blocks_[i].reading);
    if (!blocks_[i].reading.empty()) committed.blocks.push_back(blocks_[i]);
  }
  if (end < blocks_.size()) committed.following = blocks_[end].reading;
  committed.original = original_;
  committed.original_offset = original_committed_;
  if (end >= blocks_.size()) {
    Cancel();
    return committed;
  }
  original_committed_ += committed.reading_chars;
  left_ += committed.text;
  blocks_.erase(blocks_.begin(), blocks_.begin() + end);
  reference_ = blocks_;
  menu_.reset();
  focus_ = 0;
  state_ = State::kComposing;
  typed_ = resized_ = false;
  held_ = true;  // seen: the next Enter commits it as it is
  requests_.clear();
  asked_.clear();
  return committed;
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

LiveEditor::View LiveEditor::GetView(const bool resize_kana) const {
  View view;
  size_t pos = 0;
  const bool kana =
      resize_kana && state_ == State::kSelecting && !menu_.has_value();
  for (size_t i = 0; i < blocks_.size(); ++i) {
    const Span& block = blocks_[i];
    const bool selected = state_ == State::kSelecting && i == focus_;
    const std::string& text =
        kana && (i == focus_ || i == focus_ + 1) && !block.reading.empty()
            ? block.reading
            : block.display;
    pos += Len(text);
    if (selected || open_ == i) view.cursor = pos;
    if (text.empty()) continue;
    view.segments.push_back({text, block.reading, selected});
  }
  if (at_end()) view.cursor = pos;
  if (menu_.has_value()) {
    view.candidates = menu_->candidates;
    view.candidate = menu_->index;
  }
  return view;
}

std::string LiveEditor::CheckInvariants(const std::string& reading) const {
  if (!active()) return blocks_.empty() ? "" : "blocks while not active";
  if (blocks_.empty()) return "active without blocks";
  // R1: the readings are the composer's.
  if (Reading() != reading) {
    return absl::StrCat("R1: reading ", Reading(), " != ", reading);
  }
  // R6: a block is selected, or the open one is shown as its reading; only
  // that may be empty.
  if (state_ == State::kSelecting) {
    if (open_.has_value()) return "R6: an open block while selecting";
    if (focus_ >= blocks_.size()) return "R6: focus out of the blocks";
    if (menu_.has_value() && !menu_->candidates.empty() &&
        (menu_->index < 0 ||
         menu_->index >= static_cast<int>(menu_->candidates.size()) ||
         menu_->candidates[menu_->index] != blocks_[focus_].display)) {
      return "R6: the candidate chosen is not shown";
    }
  } else {
    if (menu_.has_value()) return "R6: a menu while composing";
    if (open_.has_value() &&
        (*open_ >= blocks_.size() ||
         blocks_[*open_].display != blocks_[*open_].reading)) {
      return "R6: the open block is not shown as its reading";
    }
  }
  for (size_t i = 0; i < blocks_.size(); ++i) {
    if (blocks_[i].reading.empty() && open_ != i) return "R6: an empty block";
    if (!blocks_[i].reading.empty() && blocks_[i].display.empty()) {
      return "R6: a block showing nothing";
    }
  }
  return "";
}

}  // namespace live
}  // namespace mozc
