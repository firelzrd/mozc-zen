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

#include "zen/learning/zen_learning.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/hash/hash.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/config_file_stream.h"
#include "base/file_util.h"
#include "base/util.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/pos_matcher.h"
#include "dictionary/user_dictionary_selection.h"
#include "dictionary/user_dictionary_util.h"
#include "request/conversion_request.h"
#include "zen/file_change_check.h"
#include "zen/learning/bias_builder.h"
#include "engine/commit_record.h"
#include "engine/commit_record_forms.h"
#include "zen/form/form_layer.h"
#include "zen/form/last_forms_store.h"
#include "zen/learning/classifier.h"
#include "zen/learning/correction_detector.h"
#include "zen/learning/learned_store.h"
#include "zenz/dictionary_reading.h"
#include "zenz/learned_bias.h"
#include "zenz/reading_alignment.h"

namespace mozc::zen {
namespace {

FileChangeCheck::Stamp UserDictionaryFilesStamp() {
  const absl::StatusOr<FileTimeStamp> words = FileUtil::GetModificationTime(
      user_dictionary::GetUserDictionaryFileName());
  const absl::StatusOr<FileTimeStamp> disabled =
      FileUtil::GetModificationTime(
          dictionary::GetDisabledUserDictionariesFileName());
  if (!words.ok() && !disabled.ok()) return std::nullopt;
  return absl::HashOf(words.ok() ? *words : 0, disabled.ok() ? *disabled : 0);
}

// The words of a table, as a fingerprint.
uint64_t WordsFingerprint(const std::vector<zenz::LearnedEntry>& words) {
  uint64_t fingerprint = words.size();
  for (const zenz::LearnedEntry& e : words) {
    fingerprint = absl::HashOf(fingerprint, e.reading, e.surface,
                               static_cast<int>(e.kind));
  }
  return fingerprint;
}

}  // namespace

ZenLearning::Options ZenLearning::DefaultOptions() {
  Options options;
  options.store_path = ConfigFileStream::GetFileName("user://zen_learning.db");
  options.dictionary_stamp = UserDictionaryFilesStamp;
  return options;
}

ZenLearning::ZenLearning(const dictionary::DictionaryInterface& dictionary,
                         dictionary::UserDictionaryInterface& user_dictionary,
                         dictionary::PosMatcher pos_matcher,
                         KanjiVariants variants, Options options,
                         Install install)
    : dictionary_(dictionary),
      user_dictionary_(user_dictionary),
      pos_matcher_(pos_matcher),
      classifier_(pos_matcher, std::move(variants)),
      options_(std::move(options)),
      install_(std::move(install)),
      store_(options_.store_path),
      reloader_(
          [this](const BiasInputs& inputs) { return Build(inputs); },
          [this](std::shared_ptr<const zenz::LearnedBias> bias) {
            Installed(std::move(bias));
          }) {
  // The last forms (form_layer.md) of this profile.
  if (!options_.store_path.empty()) {
    zen::form::LastFormsStore::Global().Load(options_.store_path + ".forms");
  }
  // The first table: the user dictionary's files are new to the check.
  CheckUserDictionary();
}

ZenLearning::~ZenLearning() {
  {
    std::lock_guard<std::mutex> lock(gap_mutex_);
    gap_stop_ = true;
  }
  gap_wake_.notify_all();
  if (gap_thread_.joinable()) gap_thread_.join();
}

void ZenLearning::RequestGap(const Correction& correction) {
  if (!options_.measure_gap || correction.sentence_reading.empty() ||
      correction.sentence_original.empty() ||
      correction.sentence_corrected.empty()) {
    return;
  }
  std::lock_guard<std::mutex> lock(gap_mutex_);
  if (gap_stop_) return;
  gap_queue_.push_back(correction);
  while (gap_queue_.size() > kMaxGapQueue) gap_queue_.pop_front();
  if (!gap_thread_.joinable()) gap_thread_ = std::thread([this] { GapLoop(); });
  gap_wake_.notify_one();
}

void ZenLearning::RecordPrediction(const ConversionRequest& request,
                                   std::string reading, std::string surface) {
  if (!options_.baseline || reading.empty() || surface.empty() ||
      !MayLearn(request)) {
    return;
  }
  std::lock_guard<std::mutex> lock(gap_mutex_);
  if (gap_stop_) return;
  prediction_queue_.push_back({request.request(), request.config(),
                               request.context().preceding_text(),
                               std::move(reading), std::move(surface)});
  while (prediction_queue_.size() > kMaxGapQueue) prediction_queue_.pop_front();
  if (!gap_thread_.joinable()) gap_thread_ = std::thread([this] { GapLoop(); });
  gap_wake_.notify_one();
}

void ZenLearning::RunPrediction(const PredictionJob& job) {
  const ConversionRequest request = ConversionRequestBuilder()
                                        .SetRequest(job.request)
                                        .SetConfig(job.config)
                                        .Build();
  const std::optional<std::vector<engine::CommitRecord::Shown>> baseline =
      options_.baseline(request, job.left_context, job.reading);
  if (!baseline.has_value() || baseline->empty()) return;
  engine::CommitRecord record;
  record.source = engine::CommitRecord::Source::kSpace;
  record.shown = *baseline;
  record.preceding_text = job.left_context;
  engine::CommitRecord::Committed committed;
  committed.reading = job.reading;
  committed.surface = job.surface;
  committed.chosen = true;
  record.committed.push_back(std::move(committed));
  CanonicalizeForLearning(&record);
  // The same as the baseline (as text, in canonical form): no signal.
  std::string shown_text;
  for (const auto& piece : record.shown) shown_text += piece.surface;
  if (shown_text == record.committed[0].surface) return;
  RecordCommitChecked(record);
}

void ZenLearning::WaitForBackground() {
  std::unique_lock<std::mutex> lock(gap_mutex_);
  background_idle_.wait(lock, [this] {
    return gap_stop_ || (gap_queue_.empty() && prediction_queue_.empty() &&
                         !background_busy_);
  });
}

void ZenLearning::GapLoop() {
  for (;;) {
    Correction correction;
    {
      std::unique_lock<std::mutex> lock(gap_mutex_);
      gap_wake_.wait(lock, [this] {
        return gap_stop_ || !gap_queue_.empty() || !prediction_queue_.empty();
      });
      if (gap_stop_) return;
      if (!prediction_queue_.empty()) {
        const PredictionJob job = std::move(prediction_queue_.front());
        prediction_queue_.pop_front();
        background_busy_ = true;
        lock.unlock();
        RunPrediction(job);
        lock.lock();
        background_busy_ = false;
        background_idle_.notify_all();
        continue;
      }
      correction = std::move(gap_queue_.front());
      gap_queue_.pop_front();
      background_busy_ = true;
    }
    const std::optional<GapResult> result = options_.measure_gap(
        {correction.sentence_left, correction.sentence_reading,
         correction.sentence_original, correction.sentence_corrected});
    // No model yet, or it could not: the entry keeps the least bonus; the
    // next time the same correction is made, it is measured again.
    if (result.has_value() && result->model != 0 &&
        store_.SetGap(correction, result->gap, result->model)) {
      Refresh();
    }
    std::lock_guard<std::mutex> lock(gap_mutex_);
    background_busy_ = false;
    background_idle_.notify_all();
  }
}

bool ZenLearning::Reads(absl::string_view reading,
                        absl::string_view surface) const {
  const zenz::ReadsAs default_reads_as = [this](absl::string_view value,
                                                absl::string_view key) {
    return zenz::DictionaryReads(dictionary_, value, key);
  };
  return zenz::SurfaceReadsAsReading(
      reading, surface,
      options_.reads_as ? options_.reads_as : default_reads_as);
}

bool ZenLearning::Record(const ConversionRequest& request,
                         Correction correction) {
  if (!MayLearn(request)) return false;
  return RecordChecked(std::move(correction));
}

bool ZenLearning::RecordChecked(Correction correction) {
  // Written past the reading (高校高校 for こうこう): never learned. The
  // texts are canonical (form_layer.md): a width does not decide it.
  if (!Reads(correction.reading, correction.chosen)) return false;
  const bool form_only = correction.original == correction.chosen;
  if (form_only && correction.original_forms == correction.chosen_forms) {
    return false;  // nothing changed
  }
  if (form_only) NoteChosenWidths(correction);
  if (!correction.lid.has_value()) {
    correction.lid =
        LookupLid(dictionary_, correction.reading, correction.chosen);
  }
  const std::optional<Classified> classified =
      form_only ? classifier_.ClassifyForm(correction.reading,
                                           correction.chosen)
                : classifier_.Classify(correction.reading,
                                       correction.original, correction.chosen,
                                       correction.lid);
  if (!classified.has_value()) return false;
  // The store keeps the texts as the user saw them: the identity of a
  // correction is the text and its widths, exactly.
  correction.original =
      zen::form::Render(zen::form::Canonicalize(correction.original).text,
                        correction.original_forms);
  correction.chosen =
      zen::form::Render(zen::form::Canonicalize(correction.chosen).text,
                        correction.chosen_forms);
  store_.Record(correction, *classified);
  Refresh();
  // The gap of a correction of the content, measured on the canonical text
  // of the sentences (what zenz scores); the entry is found again by its
  // rendered texts. A form-only one has none (it is not pushed).
  if (!form_only) RequestGap(correction);
  return true;
}

int ZenLearning::RecordCommit(const ConversionRequest& request,
                              const engine::CommitRecord& record) {
  if (!MayLearn(request)) return 0;
  return RecordCommitChecked(record);
}

int ZenLearning::RecordCommitChecked(const engine::CommitRecord& record) {
  int stored = 0;
  for (Correction& correction : DetectCorrections(record, dictionary_)) {
    if (options_.on_correction) {
      options_.on_correction(correction.reading, correction.original);
    }
    // What the correction left of the learning's own output is a loss
    // there (§5.2), whether or not the correction itself is learned.
    bool lost = false;
    for (size_t i = 0; i < correction.lost.size(); ++i) {
      const zenz::AppliedRef& unit = correction.lost[i];
      if (unit == nullptr) continue;
      lost |= store_.RecordLoss(*unit, i < correction.lost_context.size()
                                           ? correction.lost_context[i]
                                           : correction.context);
    }
    if (RecordChecked(std::move(correction))) ++stored;
    else if (lost) Refresh();
  }
  return stored;
}

void ZenLearning::DeleteSurface(absl::string_view reading,
                                absl::string_view surface) {
  store_.DeleteSurface(reading, surface);
  Refresh();
}

// The user chose another width of a text zenz wrote: the last form of each
// group it touches (form_layer.md: only an explicit choice moves it).
void ZenLearning::NoteChosenWidths(const Correction& correction) {
  const std::string text =
      zen::form::Canonicalize(correction.chosen).text.str();
  size_t i = 0;
  bool moved = false;
  for (const char32_t c : Util::Utf8ToUtf32(text)) {
    const bool was = correction.original_forms.IsVariantAt(i);
    const bool now = correction.chosen_forms.IsVariantAt(i);
    ++i;
    const zen::form::FormGroup group = zen::form::GroupOf(c);
    if (was == now || group == zen::form::FormGroup::kNone) continue;
    const zen::form::Width canonical = zen::form::CanonicalWidth(group);
    const zen::form::Width other = canonical == zen::form::Width::kHalf
                                       ? zen::form::Width::kFull
                                       : zen::form::Width::kHalf;
    zen::form::LastFormsStore::Global().Choose(group, now ? other : canonical);
    moved = true;
  }
  if (moved && !options_.store_path.empty()) {
    zen::form::LastFormsStore::Global().Save(options_.store_path + ".forms");
  }
}

void ZenLearning::Clear() {
  zen::form::LastFormsStore::Global().Clear();
  if (!options_.store_path.empty()) {
    FileUtil::UnlinkIfExists(options_.store_path + ".forms").IgnoreError();
  }
  store_.Clear();
  Refresh();
}

void ZenLearning::Refresh() {
  std::lock_guard<std::mutex> lock(mutex_);
  inputs_.store_generation = store_.generation();
  // (Equal inputs change nothing: a deletion that deleted nothing.)
  reloader_.Want(inputs_);
}

void ZenLearning::CheckUserDictionary() {
  // Before any read of the words: a change after it is a new stamp.
  const FileChangeCheck::Stamp stamp = options_.dictionary_stamp
                                           ? options_.dictionary_stamp()
                                           : std::nullopt;
  std::lock_guard<std::mutex> lock(mutex_);
  if (!check_.ShouldRead(stamp)) return;
  inputs_.dictionary_stamp = stamp;
  ++inputs_.dictionary_read;
  inputs_.store_generation = store_.generation();
  reloader_.Want(inputs_);
}

std::unique_ptr<const zenz::LearnedBias> ZenLearning::Build(
    const BiasInputs& inputs) {
  // The words as the dictionary has them once a reload under way is done.
  user_dictionary_.WaitForReloader();
  std::vector<zenz::LearnedEntry> words =
      UserDictionaryEntries(user_dictionary_, pos_matcher_);
  const uint64_t fingerprint = WordsFingerprint(words);
  LearnedStore::Snapshot snapshot = store_.GetSnapshot();
  const Of of = {snapshot.generation, fingerprint};
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // The read FileChangeCheck asked for (once per read).
    if (inputs.dictionary_read != accepted_read_) {
      accepted_read_ = inputs.dictionary_read;
      check_.Accept(inputs.dictionary_stamp, absl::StrCat(fingerprint));
    }
    // The same table as the one in use (a confirming read of the files):
    // none (the one in use stays).
    if (installed_ == of) return nullptr;
    built_ = of;
  }
  // The store keeps the texts as the user saw them (widths included). The
  // decode is pushed canonical text; the widths are kept apart, for the exit
  // (form_layer.md §6). An entry whose original and surface are one text is
  // a form-only correction: it is never pushed.
  std::vector<zenz::LearnedEntry> entries;
  std::vector<zenz::LearnedForm> forms;
  for (zenz::LearnedEntry& entry : snapshot.entries) {
    const zen::form::Folded surface = zen::form::Canonicalize(entry.surface);
    const zen::form::Folded original = zen::form::Canonicalize(entry.original);
    forms.push_back({entry.reading, surface.text.str(), surface.forms});
    if (!entry.original.empty() && original.text == surface.text) continue;
    entry.original = original.text.str();
    entry.surface = surface.text.str();
    // The same correction in two widths is one for the decode: the most
    // recent (the later) stands.
    std::erase_if(entries, [&](const zenz::LearnedEntry& e) {
      return e.reading == entry.reading && e.original == entry.original &&
             e.surface == entry.surface;
    });
    entries.push_back(std::move(entry));
  }
  entries.insert(entries.end(), std::make_move_iterator(words.begin()),
                 std::make_move_iterator(words.end()));
  return std::make_unique<const zenz::LearnedBias>(std::move(entries),
                                                   std::move(forms));
}

void ZenLearning::Installed(std::shared_ptr<const zenz::LearnedBias> bias) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    installed_ = built_;  // one build at a time: the one just built
  }
  install_(std::move(bias));
}

}  // namespace mozc::zen
