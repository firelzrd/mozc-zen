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

#include "zen/learning/learned_store.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/clock.h"
#include "base/file_util.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "zen/learning/classifier.h"
#include "zen/learning/learned_store.pb.h"
#include "zenz/learned_bias.h"
#include "zenz/learning_policy.h"

namespace mozc::zen {
namespace {

using zenz::LearnedContext;
using zenz::LearnedEntry;
using zenz::LearnedKind;

bool SameContext(const LearnedContext& a, const LearnedContext& b) {
  // The bag of the sentence is part of the context: the same left and right
  // in another sentence is another context (zenz_learning.md section 10.4).
  return a.left == b.left && a.left2 == b.left2 && a.right == b.right &&
         a.right_end == b.right_end && a.words == b.words;
}

LearnedRecord::Kind ToProto(LearnedKind kind) {
  switch (kind) {
    case LearnedKind::kName:
      return LearnedRecord::NAME;
    case LearnedKind::kDictionary:
      return LearnedRecord::DICTIONARY;
    case LearnedKind::kOrthographic:
      return LearnedRecord::ORTHOGRAPHIC;
    case LearnedKind::kHomophone:
      return LearnedRecord::HOMOPHONE;
  }
  return LearnedRecord::HOMOPHONE;
}

LearnedKind FromProto(LearnedRecord::Kind kind) {
  switch (kind) {
    case LearnedRecord::NAME:
      return LearnedKind::kName;
    case LearnedRecord::DICTIONARY:
      return LearnedKind::kDictionary;
    case LearnedRecord::ORTHOGRAPHIC:
      return LearnedKind::kOrthographic;
    case LearnedRecord::HOMOPHONE:
      return LearnedKind::kHomophone;
  }
  return LearnedKind::kHomophone;
}

}  // namespace

bool MayLearn(const ConversionRequest& request) {
  return !request.incognito_mode() &&
         request.config().history_learning_level() ==
             config::Config::DEFAULT_HISTORY &&
         request.composer().GetInputFieldType() != commands::Context::PASSWORD;
}

LearnedStore::LearnedStore(std::string path) : path_(std::move(path)) {
  if (!path_.empty()) writer_ = std::thread([this] { WriterLoop(); });
}

LearnedStore::~LearnedStore() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  changed_.notify_all();
  if (writer_.joinable()) writer_.join();
}

void LearnedStore::LoadLocked() const {
  if (loaded_) return;
  loaded_ = true;
  if (path_.empty()) return;
  absl::StatusOr<std::string> contents = FileUtil::GetContents(path_);
  if (!contents.ok()) {
    if (!absl::IsNotFound(contents.status())) {
      LOG(WARNING) << "zen learning: cannot read " << path_ << ": "
                   << contents.status();
    }
    return;
  }
  LearnedStoreData data;
  if (!data.ParseFromString(*contents)) {
    LOG(WARNING) << "zen learning: " << path_ << " is broken; not read";
    return;
  }
  if (data.version() != kVersion) {
    LOG(WARNING) << "zen learning: " << path_ << " is of version "
                 << data.version() << ", not " << kVersion << "; not read";
    // Not lost: the file of an older version is kept beside it, once.
    if (data.version() < kVersion) {
      const std::string backup = absl::StrCat(path_, ".v", data.version());
      if (!FileUtil::FileExists(backup).ok()) {
        if (const absl::Status copied = FileUtil::CopyFile(path_, backup);
            !copied.ok()) {
          LOG(WARNING) << "zen learning: cannot keep " << path_ << " as "
                       << backup << ": " << copied;
        }
      }
    }
    return;
  }
  for (const LearnedRecord& record : data.records()) {
    Stored stored;
    LearnedEntry& entry = stored.entry;
    entry.reading = record.reading();
    entry.original = record.original();
    entry.surface = record.surface();
    entry.kind = FromProto(record.kind());
    entry.triggered = record.triggered();
    for (const LearnedRecord::Context& context : record.contexts()) {
      entry.contexts.push_back(
          {context.left(), context.left2(), context.right(),
           context.right_end(),
           std::min<uint32_t>(context.has_count() ? context.count() : 1,
                              kMaxCount),
           std::min<uint32_t>(context.losses(), kMaxCount),
           std::max(context.gap(), 0.0), context.gap_model(),
           {context.words().begin(), context.words().end()}});
      std::vector<uint32_t>& words = entry.contexts.back().words;
      std::sort(words.begin(), words.end());
      words.erase(std::unique(words.begin(), words.end()), words.end());
      if (words.size() > zenz::learning_policy::kMaxWords) {
        words.resize(zenz::learning_policy::kMaxWords);
      }
    }
    if (entry.contexts.size() > kMaxContexts) {
      entry.contexts.erase(
          entry.contexts.begin(),
          entry.contexts.end() - static_cast<ptrdiff_t>(kMaxContexts));
    }
    stored.last_used = absl::FromUnixMicros(record.last_used_us());
    Insert(std::move(stored));
  }
  while (entries_.size() > kMaxEntries) Erase(entries_.begin());
}

void LearnedStore::Erase(List::iterator it) const {
  index_.erase(KeyOf(it->entry));
  entries_.erase(it);
}

void LearnedStore::Insert(Stored stored) const {
  Key key = KeyOf(stored.entry);
  if (const auto it = index_.find(key); it != index_.end()) Erase(it->second);
  entries_.push_back(std::move(stored));
  index_.emplace(std::move(key), std::prev(entries_.end()));
}

void LearnedStore::ChangedLocked() {
  ++generation_;
  dirty_ = true;
  changed_.notify_all();
}

void LearnedStore::Record(const Correction& correction,
                          const Classified& classified) {
  const absl::Time now = Clock::GetAbslTime();
  std::lock_guard<std::mutex> lock(mutex_);
  LoadLocked();
  // The newest correction wins where it was made: X -> Y removes from
  // Y -> X the contexts that are the same (an opposite correction in
  // another context is kept: ctx-learn, LearnedBias resolves the conflict
  // by the context); an entry left without context goes.
  if (const auto it = index_.find(
          Key{correction.reading, correction.chosen, correction.original});
      it != index_.end()) {
    std::erase_if(it->second->entry.contexts,
                  [&](const LearnedContext& context) {
                    return SameContext(context, correction.context);
                  });
    if (it->second->entry.contexts.empty()) Erase(it->second);
  }
  // The same output corrected to another word in the same context: the
  // newest wins there too (the entries of the same reading and original
  // that have this context lose it); the entry left without context goes.
  for (auto it = entries_.begin(); it != entries_.end();) {
    const auto next = std::next(it);
    LearnedEntry& other = it->entry;
    if (other.reading == correction.reading &&
        other.original == correction.original &&
        other.surface != correction.chosen) {
      std::erase_if(other.contexts, [&](const LearnedContext& context) {
        return SameContext(context, correction.context);
      });
      if (other.contexts.empty()) Erase(it);
    }
    it = next;
  }
  Stored stored;
  if (const auto it = index_.find(
          Key{correction.reading, correction.original, correction.chosen});
      it != index_.end()) {
    stored = *it->second;
  } else {
    stored.entry.reading = correction.reading;
    stored.entry.original = correction.original;
    stored.entry.surface = correction.chosen;
  }
  LearnedEntry& entry = stored.entry;
  entry.kind = classified.kind;
  // The trigger asks whether the model would write the original; a reading
  // the gate left in kana is not what it would write (感じ or かんじ, and the
  // user's 漢字), so there is nothing to wait for.
  entry.triggered = classified.triggered && !correction.unconverted;
  // The same correction in the same context again: the output was still
  // wrong, which counts (§5); a new context starts at 1 and never touches
  // another's count.
  LearnedContext recorded = correction.context;
  recorded.count = 1;
  std::erase_if(entry.contexts, [&](const LearnedContext& context) {
    if (!SameContext(context, correction.context)) return false;
    recorded.count = std::min(context.count + 1, kMaxCount);
    // The losses seen there stay (a context known by them first).
    recorded.losses = context.losses;
    // The gap measured before holds until the new one is (SetGap).
    recorded.gap = context.gap;
    recorded.gap_model = context.gap_model;
    return true;
  });
  entry.contexts.push_back(std::move(recorded));
  if (entry.contexts.size() > kMaxContexts) {
    entry.contexts.erase(entry.contexts.begin());
  }
  stored.last_used = now;
  Insert(std::move(stored));  // the most recently recorded
  while (entries_.size() > kMaxEntries) Erase(entries_.begin());
  ChangedLocked();
}

bool LearnedStore::RecordLoss(const zenz::AppliedUnit& unit,
                              const zenz::LearnedContext& context) {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadLocked();
  const auto it = index_.find(Key{unit.reading, unit.original, unit.surface});
  if (it == index_.end()) return false;
  LearnedEntry& entry = it->second->entry;
  LearnedContext* found = nullptr;
  for (LearnedContext& c : entry.contexts) {
    if (SameContext(c, context)) found = &c;
  }
  if (found == nullptr) {
    // Known by its losses only: it claims nothing (count 0).
    LearnedContext added = context;
    added.count = 0;
    added.losses = 0;
    added.gap = 0.0;
    added.gap_model = 0;
    entry.contexts.push_back(std::move(added));
    if (entry.contexts.size() > kMaxContexts) {
      entry.contexts.erase(entry.contexts.begin());
    }
    found = &entry.contexts.back();
  }
  found->losses = std::min(found->losses + 1, kMaxCount);
  ChangedLocked();
  return true;
}

bool LearnedStore::SetGap(const Correction& correction, double gap,
                          uint64_t model) {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadLocked();
  const auto it = index_.find(
      Key{correction.reading, correction.original, correction.chosen});
  if (it == index_.end()) return false;
  for (LearnedContext& context : it->second->entry.contexts) {
    if (!SameContext(context, correction.context)) continue;
    context.gap = std::max(gap, 0.0);
    context.gap_model = model;
    ChangedLocked();
    return true;
  }
  return false;
}

void LearnedStore::DeleteSurface(absl::string_view reading,
                                 absl::string_view surface) {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadLocked();
  bool changed = false;
  for (auto it = entries_.begin(); it != entries_.end();) {
    const auto next = std::next(it);
    if (it->entry.reading == reading && it->entry.surface == surface) {
      Erase(it);
      changed = true;
    }
    it = next;
  }
  if (changed) ChangedLocked();
}

void LearnedStore::Clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  // What the file holds is not wanted any more: not read.
  loaded_ = true;
  entries_.clear();
  index_.clear();
  ChangedLocked();
}

LearnedStore::Snapshot LearnedStore::GetSnapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  LoadLocked();
  Snapshot snapshot;
  snapshot.generation = generation_.load();
  snapshot.entries.reserve(entries_.size());
  for (const Stored& stored : entries_) snapshot.entries.push_back(stored.entry);
  return snapshot;
}

std::string LearnedStore::SerializeLocked() const {
  LearnedStoreData data;
  data.set_version(kVersion);
  for (const Stored& stored : entries_) {
    const LearnedEntry& entry = stored.entry;
    LearnedRecord& record = *data.add_records();
    record.set_reading(entry.reading);
    record.set_original(entry.original);
    record.set_surface(entry.surface);
    record.set_kind(ToProto(entry.kind));
    record.set_triggered(entry.triggered);
    for (const LearnedContext& context : entry.contexts) {
      LearnedRecord::Context& c = *record.add_contexts();
      c.set_left(context.left);
      c.set_left2(context.left2);
      c.set_right(context.right);
      if (context.right_end) c.set_right_end(true);
      if (context.count != 1) c.set_count(context.count);
      if (context.losses > 0) c.set_losses(context.losses);
      if (context.gap_model != 0) {
        c.set_gap(context.gap);
        c.set_gap_model(context.gap_model);
      }
      for (const uint32_t word : context.words) c.add_words(word);
    }
    record.set_last_used_us(absl::ToUnixMicros(stored.last_used));
  }
  return data.SerializeAsString();
}

void LearnedStore::Write(const std::string& data, bool empty) const {
  const std::string temporary = absl::StrCat(path_, ".tmp");
  if (empty) {
    // Nothing learned: no file.
    if (absl::Status s = FileUtil::UnlinkIfExists(path_); !s.ok()) {
      LOG(WARNING) << "zen learning: cannot remove " << path_ << ": " << s;
    }
    FileUtil::UnlinkIfExists(temporary).IgnoreError();
    return;
  }
  if (absl::Status s = FileUtil::SetContents(temporary, data); !s.ok()) {
    LOG(WARNING) << "zen learning: cannot write " << temporary << ": " << s;
    return;
  }
  if (absl::Status s = FileUtil::AtomicRename(temporary, path_); !s.ok()) {
    LOG(WARNING) << "zen learning: cannot replace " << path_ << ": " << s;
  }
}

void LearnedStore::WriterLoop() {
  std::unique_lock<std::mutex> lock(mutex_);
  while (true) {
    changed_.wait(lock, [this] { return dirty_ || stop_; });
    if (!dirty_) return;  // stopped, all written
    dirty_ = false;
    writing_ = true;
    const std::string data = SerializeLocked();
    const bool empty = entries_.empty();
    lock.unlock();
    Write(data, empty);
    lock.lock();
    writing_ = false;
    changed_.notify_all();
  }
}

void LearnedStore::WaitForWrites() const {
  if (path_.empty()) return;
  std::unique_lock<std::mutex> lock(mutex_);
  changed_.wait(lock, [this] { return !dirty_ && !writing_; });
}

}  // namespace mozc::zen
