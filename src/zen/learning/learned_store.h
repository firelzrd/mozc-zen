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

#ifndef MOZC_ZEN_LEARNING_LEARNED_STORE_H_
#define MOZC_ZEN_LEARNING_LEARNED_STORE_H_

// The corrections zenz has learned (docs/design_doc/zenz_learning.md §4),
// kept in a file (user://zen_learning.db) that the engine's process alone
// writes. User dictionary words are not kept here: they are taken from the
// dictionary each time the table is built (§4, §7).
//
// Threads: every method may be called from any thread. The file is read
// at the first call that needs it and written in the background (a
// temporary file renamed over it), after each change; changes that come
// while a write runs are written together next.

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "engine/commit_record.h"
#include "request/conversion_request.h"
#include "zen/form/form_layer.h"
#include "zen/learning/classifier.h"
#include "zenz/learned_bias.h"

namespace mozc::zen {

// Whether a commit made under `request` may be learned (§4: as Mozc's own
// learning): not in incognito mode (ConversionRequest::incognito_mode: the
// config's, the client's request's, or the commit's), with the history
// learning level DEFAULT (READ_ONLY reads only), and not in a password
// field. The one place this is decided: nothing is detected or recorded
// otherwise.
bool MayLearn(const ConversionRequest& request);

// A correction (§2): what zenz wrote for a reading and what the user
// committed instead, in its context.
struct Correction {
  std::string reading;   // hiragana
  // What zenz wrote (S0's span) and what was committed, as canonical text
  // (docs/design_doc/form_layer.md): width pairs folded. Their widths are
  // `original_forms` and `chosen_forms`; a correction whose texts are the
  // same and whose forms differ is a form-only correction (the user chose
  // another width of the same text). The store keeps both as the user saw
  // them (ZenLearning::Record renders them).
  std::string original;
  std::string chosen;
  zen::form::FormRecord original_forms;
  zen::form::FormRecord chosen_forms;
  // The original is a reading the confidence gate left in kana (not what
  // the model would write there: it was not sure): the entry does not wait
  // for the model to write it (not triggered).
  bool unconverted = false;
  zenz::LearnedContext context;
  // The POS of (reading, chosen) in the dictionaries (LookupLid); nullopt:
  // in none.
  std::optional<uint16_t> lid;
  // How it was committed.
  engine::CommitRecord::Source source = engine::CommitRecord::Source::kSpace;
  // The sentence the correction was made in, to measure how much more
  // probable zenz found its own output (ZenLearning::GapQuery): the reading
  // of what was shown (S0) and its surface, S0 with this correction alone
  // made, and the text before the input. Empty: not known.
  std::string sentence_reading;
  std::string sentence_original;
  std::string sentence_corrected;
  std::string sentence_left;
  // The entries of the learned bias that wrote parts of `original` this
  // correction did not keep (zenz_learning.md §5.2): a loss for each of
  // them in `context` (LearnedStore::RecordLoss).
  std::vector<zenz::AppliedRef> lost;
  // The context of each loss (as `lost`): where the unit wrote, i.e. what
  // stands before it and what follows its reading.
  std::vector<zenz::LearnedContext> lost_context;
};

class LearnedStore {
 public:
  // 3: the readings are canonical (form_layer.md) and the texts are kept
  // as the user saw them, widths included. The file of version 2 (the
  // development builds of 1.4.0) is not read; it is kept as `.v2`.
  static constexpr uint32_t kVersion = 3;
  static constexpr size_t kMaxEntries = 10000;
  static constexpr size_t kMaxContexts = 8;
  // The most a correction repeated in one context counts (§5).
  static constexpr uint32_t kMaxCount = 10;

  // `path`: the file; empty: kept in memory only.
  explicit LearnedStore(std::string path);
  LearnedStore(const LearnedStore&) = delete;
  LearnedStore& operator=(const LearnedStore&) = delete;
  // Finishes writing the changes made.
  ~LearnedStore();

  // The output of the entry `unit` (its key) was committed as something
  // else in `context`: counts a loss for it there (a context only known by
  // its losses is added if the entry has none like it). False: the entry is
  // not in the store (it was deleted, or cleared since).
  bool RecordLoss(const zenz::AppliedUnit& unit,
                  const zenz::LearnedContext& context);

  // Records `correction`, learned as `classified` (Classifier::Classify),
  // now (Clock): the entry (reading, original, chosen) takes the kind and
  // the trigger of this record and the context (the oldest of more than
  // kMaxContexts is dropped; one recorded before moves to the newest); the
  // reverse entry (reading, chosen, original) is removed (the newest
  // correction wins); past kMaxEntries, the least recently recorded entry
  // is dropped.
  void Record(const Correction& correction, const Classified& classified);
  // Sets the gap measured for the context of `correction` of its entry (the
  // entry Record made, when the model was not asked yet), measured with
  // `model` (zenz::ModelIdentityOf, not 0). Returns false where the entry or
  // the context is no more there (it was replaced or forgotten meanwhile).
  bool SetGap(const Correction& correction, double gap, uint64_t model);
  // Removes the entries of `reading` whose surface is `surface` (a
  // candidate deleted from the history).
  void DeleteSurface(absl::string_view reading, absl::string_view surface);
  // Removes every entry (the file with them).
  void Clear();

  struct Snapshot {
    uint64_t generation = 0;
    std::vector<zenz::LearnedEntry> entries;  // least recently recorded first
  };
  // The entries now, with the generation they are of.
  Snapshot GetSnapshot() const;
  // Changes at each change of the entries (not when the file is read).
  uint64_t generation() const { return generation_.load(); }

  // Waits until the changes made so far are written; for tests.
  void WaitForWrites() const;

 private:
  struct Stored {
    zenz::LearnedEntry entry;
    absl::Time last_used;
  };
  using Key = std::tuple<std::string, std::string, std::string>;
  using List = std::list<Stored>;

  static Key KeyOf(const zenz::LearnedEntry& entry) {
    return {entry.reading, entry.original, entry.surface};
  }
  void LoadLocked() const;
  void Erase(List::iterator it) const;
  void Insert(Stored stored) const;
  void ChangedLocked();
  void WriterLoop();
  std::string SerializeLocked() const;
  void Write(const std::string& data, bool empty) const;

  const std::string path_;
  mutable std::mutex mutex_;
  mutable std::condition_variable changed_;
  // Guarded by mutex_; filled at the first use (LoadLocked).
  mutable bool loaded_ = false;
  mutable List entries_;  // the least recently recorded first
  mutable absl::flat_hash_map<Key, List::iterator> index_;
  bool dirty_ = false;    // changed since the last write began
  bool writing_ = false;  // a write runs
  bool stop_ = false;
  std::atomic<uint64_t> generation_ = 0;
  std::thread writer_;  // none without a file
};

}  // namespace mozc::zen

#endif  // MOZC_ZEN_LEARNING_LEARNED_STORE_H_
