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

#include <cstdint>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/hash/hash.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/config_file_stream.h"
#include "base/file_util.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/pos_matcher.h"
#include "dictionary/user_dictionary_selection.h"
#include "dictionary/user_dictionary_util.h"
#include "request/conversion_request.h"
#include "zen/file_change_check.h"
#include "zen/learning/bias_builder.h"
#include "engine/commit_record.h"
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
  // The first table: the user dictionary's files are new to the check.
  CheckUserDictionary();
}

ZenLearning::~ZenLearning() = default;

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
  // Written past the reading (高校高校 for こうこう): never learned.
  if (!Reads(correction.reading, correction.chosen)) return false;
  if (!correction.lid.has_value()) {
    correction.lid =
        LookupLid(dictionary_, correction.reading, correction.chosen);
  }
  const std::optional<Classified> classified =
      classifier_.Classify(correction.reading, correction.original,
                           correction.chosen, correction.lid);
  if (!classified.has_value()) return false;
  store_.Record(correction, *classified);
  Refresh();
  return true;
}

int ZenLearning::RecordCommit(const ConversionRequest& request,
                              const engine::CommitRecord& record) {
  if (!MayLearn(request)) return 0;
  int stored = 0;
  for (Correction& correction : DetectCorrections(record, dictionary_)) {
    if (options_.on_correction) {
      options_.on_correction(correction.reading, correction.original);
    }
    if (Record(request, std::move(correction))) ++stored;
  }
  return stored;
}

void ZenLearning::DeleteSurface(absl::string_view reading,
                                absl::string_view surface) {
  store_.DeleteSurface(reading, surface);
  Refresh();
}

void ZenLearning::Clear() {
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
  // What was stored that does not read as its reading stays in the store,
  // unused.
  std::vector<zenz::LearnedEntry> entries;
  for (zenz::LearnedEntry& e : snapshot.entries) {
    if (Reads(e.reading, e.surface)) entries.push_back(std::move(e));
  }
  entries.insert(entries.end(), std::make_move_iterator(words.begin()),
                 std::make_move_iterator(words.end()));
  return std::make_unique<const zenz::LearnedBias>(std::move(entries));
}

void ZenLearning::Installed(std::shared_ptr<const zenz::LearnedBias> bias) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    installed_ = built_;  // one build at a time: the one just built
  }
  install_(std::move(bias));
}

}  // namespace mozc::zen
