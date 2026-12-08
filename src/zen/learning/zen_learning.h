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

#ifndef MOZC_ZEN_LEARNING_ZEN_LEARNING_H_
#define MOZC_ZEN_LEARNING_ZEN_LEARNING_H_

// The engine's learning for zenz (docs/design_doc/zenz_learning.md §1
// ②–④, §4, §7): a correction is classified and stored (LearnedStore), and
// the table zenz decodes with (LearnedBias: the corrections and the user
// dictionary's words) is built in the background (EngineReloader) and
// handed over (Install) whenever what it is built from changes: a
// correction recorded or deleted, the learning cleared, the user
// dictionary changed. Only the latest is built.
//
// Threads: the methods may be called from any thread; Install is called
// on the reloader's thread.

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "absl/strings/string_view.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/pos_matcher.h"
#include "engine/commit_record.h"
#include "request/conversion_request.h"
#include "zen/engine_reloader.h"
#include "zen/file_change_check.h"
#include "zen/learning/classifier.h"
#include "zen/learning/learned_store.h"
#include "zenz/learned_bias.h"
#include "zenz/reading_alignment.h"

namespace mozc::zen {

// What the table is built from (§7); a change of any is a new table. (The
// strength policy applies when decoding: not an input.)
struct BiasInputs {
  uint64_t store_generation = 0;  // LearnedStore::generation()
  // The user dictionary's files (its file and the selection of disabled
  // dictionaries), and the read of them FileChangeCheck asked for.
  FileChangeCheck::Stamp dictionary_stamp;
  uint64_t dictionary_read = 0;
  bool operator==(const BiasInputs&) const = default;
};

class ZenLearning {
 public:
  // What a correction's gap is measured over (§5): how much more probable
  // the model finds the sentence it wrote than the sentence corrected.
  struct GapQuery {
    std::string left_context;  // the text before the input
    std::string reading;       // of both sentences
    std::string original;      // the sentence shown (S0)
    std::string corrected;     // S0 with the correction made
  };
  struct GapResult {
    // log P(original) - log P(corrected) of the model, without any bonus.
    double gap = 0.0;
    uint64_t model = 0;  // zenz::ModelIdentityOf of the model's file
  };

  // Takes the table built (on the reloader's thread).
  using Install = std::function<void(std::shared_ptr<const zenz::LearnedBias>)>;

  struct Options {
    // The corrections' file; empty: kept in memory only.
    std::string store_path;
    // The stamp of the user dictionary's files (a cheap look, no read).
    std::function<FileChangeCheck::Stamp()> dictionary_stamp;
    // Whether a kanji run reads as a key (zenz::ReadsAs); a surface that
    // does not read as its reading is never learned nor used (§2). Empty:
    // the dictionary's words (zenz::DictionaryReads).
    zenz::ReadsAs reads_as;
    // Called for every correction detected in a commit (what zenz wrote,
    // `original`, was changed for `reading`), whether it is stored or not;
    // empty: none. The engine forgets from Mozc's history what zenz wrote
    // and the user rejected (prediction_history.md §2.4).
    std::function<void(absl::string_view reading, absl::string_view original)>
        on_correction;
    // Measures a gap with the model in use (nullopt: no model, or it could
    // not): called on a thread of its own (it may take tens of
    // milliseconds), for each correction stored; the gap is then stored
    // with the correction's context (LearnedStore::SetGap). Empty: no gap
    // is measured, the bonus is the least one.
    std::function<std::optional<GapResult>(const GapQuery&)> measure_gap;
    // The model's first candidate for `reading` after `left_context`, as the
    // pieces it wrote (the baseline B of Tab learning, prediction_history.md
    // §2.9), with the learning's own state in use; nullopt: no model, or it
    // could not. Called on the learning's thread.
    std::function<std::optional<std::vector<engine::CommitRecord::Shown>>(
        const ConversionRequest& request, absl::string_view left_context,
        absl::string_view reading)>
        baseline;
  };
  // The engine's: user://zen_learning.db, and the modification times of
  // the user dictionary (user://user_dictionary.db) and of the profile's
  // disabled_user_dictionaries.
  static Options DefaultOptions();

  // `dictionary`: Mozc's (the system and the user dictionary, for the POS
  // of a correction), `user_dictionary` (its words), `pos_matcher` (of
  // their data set): owned by the engine, outliving this. Builds the first
  // table at once (in the background).
  ZenLearning(const dictionary::DictionaryInterface& dictionary,
              dictionary::UserDictionaryInterface& user_dictionary,
              dictionary::PosMatcher pos_matcher, KanjiVariants variants,
              Options options, Install install);
  ZenLearning(const ZenLearning&) = delete;
  ZenLearning& operator=(const ZenLearning&) = delete;
  ~ZenLearning();

  // Learns `correction` committed under `request` (§2–§4): not when
  // MayLearn(request) is false; else classified (the POS looked up in the
  // dictionaries, LookupLid, unless given) and stored if it is learned.
  // Returns whether it was stored.
  bool Record(const ConversionRequest& request, Correction correction);
  // Learns the corrections of the commit `record` made under `request`
  // (§2: DetectCorrections, with the dictionaries), each as Record: nothing is detected when
  // MayLearn(request) is false. Returns how many were stored.
  int RecordCommit(const ConversionRequest& request,
                   const engine::CommitRecord& record);
  // A prediction chosen with Tab and committed (an explicit act of the user,
  // prediction_history.md §2.9): in the background, compared with the
  // baseline for its whole reading; the part that differs is learned as a
  // correction (won), where it is the same nothing is. `reading` is the
  // query form. Nothing is done where MayLearn(request) is false, or the
  // model gives no baseline.
  void RecordPrediction(const ConversionRequest& request, std::string reading,
                        std::string surface);
  // Waits until what was handed to the background (gaps, predictions) is
  // done; for tests and tools.
  void WaitForBackground();
  // A candidate deleted from the history (Converter::
  // DeleteCandidateFromHistory): the corrections to it are forgotten.
  void DeleteSurface(absl::string_view reading, absl::string_view surface);
  // The learning cleared (Engine::ClearUserHistory): every correction.
  void Clear();
  // The user dictionary may have changed (it was asked to reload): looks at
  // its files' stamp and builds a new table if they changed.
  void CheckUserDictionary();

  const LearnedStore& store() const { return store_; }

 private:
  std::unique_ptr<const zenz::LearnedBias> Build(const BiasInputs& inputs);
  // Hands `correction`'s gap to be measured on the gap thread.
  void RequestGap(const Correction& correction);
  void GapLoop();
  // The same as Record / RecordCommit, the request's permission given.
  bool RecordChecked(Correction correction);
  int RecordCommitChecked(const engine::CommitRecord& record);
  struct PredictionJob {
    // The request's own copies: the job runs after it is gone.
    commands::Request request;
    config::Config config;
    std::string left_context;
    std::string reading;
    std::string surface;
  };
  void RunPrediction(const PredictionJob& job);
  void Installed(std::shared_ptr<const zenz::LearnedBias> bias);
  // The store changed: a table for it.
  void Refresh();
  // Whether `surface` reads as `reading` (Options::reads_as).
  bool Reads(absl::string_view reading, absl::string_view surface) const;

  const dictionary::DictionaryInterface& dictionary_;
  dictionary::UserDictionaryInterface& user_dictionary_;
  const dictionary::PosMatcher pos_matcher_;
  const Classifier classifier_;
  const Options options_;
  const Install install_;
  void NoteChosenWidths(const Correction& correction);
  LearnedStore store_;

  std::mutex mutex_;
  // Guarded by mutex_.
  BiasInputs inputs_;  // wanted last
  FileChangeCheck check_;
  uint64_t accepted_read_ = 0;  // the last dictionary_read given to check_
  // What a table is of: the store's generation and the user dictionary's
  // words (a fingerprint). The one installed last, and the one built last.
  struct Of {
    uint64_t generation = 0;
    uint64_t words = 0;
    bool operator==(const Of&) const = default;
  };
  std::optional<Of> installed_;
  std::optional<Of> built_;

  // The corrections whose gap is to be measured (the newest last; the
  // oldest of too many is given up), and the thread that measures them
  // (started with the first).
  static constexpr size_t kMaxGapQueue = 16;
  std::mutex gap_mutex_;
  std::condition_variable gap_wake_;
  std::deque<Correction> gap_queue_;  // guarded by gap_mutex_
  std::deque<PredictionJob> prediction_queue_;  // guarded by gap_mutex_
  bool background_busy_ = false;                // guarded by gap_mutex_
  std::condition_variable background_idle_;
  bool gap_stop_ = false;             // guarded by gap_mutex_
  std::thread gap_thread_;            // started under gap_mutex_

  // Last: its thread stops first.
  EngineReloader<BiasInputs, const zenz::LearnedBias> reloader_;
};

}  // namespace mozc::zen

#endif  // MOZC_ZEN_LEARNING_ZEN_LEARNING_H_
