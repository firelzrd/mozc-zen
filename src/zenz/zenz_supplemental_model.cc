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

#include "zenz/zenz_supplemental_model.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "base/strings/japanese.h"
#include "base/strings/unicode.h"
#include "base/util.h"
#include "composer/composer.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "converter/attribute.h"
#include "converter/inner_segment.h"
#include "prediction/result.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "zen/form/form_layer.h"
#include "zen/form/form_rules_config.h"
#include "zen/form/last_forms_store.h"
#include "zenz/dictionary_reading.h"
#include "zenz/reading_alignment.h"
#include "zenz/zenz_model.h"

namespace mozc::zenz {
namespace {

constexpr absl::string_view kTrailingPunctuation[] = {"。", "、", "！", "？",
                                                       "!", "?", ".", ","};

// The model sometimes ends a sentence with punctuation that was not typed.
std::string StripAddedPunctuation(absl::string_view key, std::string value) {
  for (bool stripped = true; stripped;) {
    stripped = false;
    for (absl::string_view p : kTrailingPunctuation) {
      if (absl::EndsWith(value, p) && !absl::EndsWith(key, p)) {
        value.resize(value.size() - p.size());
        stripped = true;
      }
    }
  }
  return value;
}

}  // namespace

namespace {

// Whether the model did not write character `i` of `result`.
bool Unwritten(const ZenzModel::GreedyResult& result, size_t i) {
  return i < result.unwritten.size() && result.unwritten[i];
}

// What a learned surface wrote character `i` of `result` by (null: the
// model did).
AppliedRef AppliedAt(const ZenzModel::GreedyResult& result, size_t i) {
  return i < result.applied.size() ? result.applied[i] : nullptr;
}

// `out.applied` as long as `out.value`, or none if none was.
void FinishApplied(ZenzModel::GreedyResult& out) {
  out.applied.resize(Util::CharsLen(out.value));
  if (std::all_of(out.applied.begin(), out.applied.end(),
                  [](const AppliedRef& a) { return a == nullptr; })) {
    out.applied.clear();
  }
}

// `result` (a conversion of `reading`) cut to the conversion of `prefix`, a
// prefix of `reading`: whole aligned pieces up to the cut, then the rest of
// `prefix` in kana (a piece cut inside a kanji run, e.g. 会議 -> かい).
std::optional<ZenzModel::GreedyResult> TruncateToReading(
    const std::string& reading, const ZenzModel::GreedyResult& result,
    const std::string& prefix) {
  std::vector<std::string> chars;
  for (absl::string_view rest = reading; !rest.empty();) {
    size_t n = 0;
    Util::Utf8ToCodepoint(rest, &n);
    n = std::max<size_t>(n, 1);
    chars.emplace_back(rest.substr(0, n));
    rest.remove_prefix(n);
  }
  // One span per reading character; pieces come out merged per kanji run.
  const std::optional<std::vector<AlignedSpan>> pieces =
      AlignToSpans(reading, result.value, chars);
  if (!pieces.has_value()) return std::nullopt;
  ZenzModel::GreedyResult out;
  size_t key_bytes = 0, value_chars = 0;
  for (const AlignedSpan& p : *pieces) {
    if (key_bytes + p.key.size() > prefix.size()) break;
    key_bytes += p.key.size();
    out.value += p.value;
    const size_t n = Util::CharsLen(p.value);
    for (size_t i = 0; i < n; ++i) {
      out.char_probs.push_back(value_chars + i < result.char_probs.size()
                                   ? result.char_probs[value_chars + i]
                                   : 1.0);
      out.unwritten.push_back(Unwritten(result, value_chars + i));
      out.applied.push_back(AppliedAt(result, value_chars + i));
    }
    value_chars += n;
  }
  const absl::string_view kana = absl::string_view(prefix).substr(key_bytes);
  out.value.append(kana);
  out.char_probs.resize(out.char_probs.size() + Util::CharsLen(kana), 1.0);
  out.unwritten.resize(Util::CharsLen(out.value), true);
  FinishApplied(out);
  return out;
}

// The conversion of `key` from `result` (a conversion of `reading`), where
// `key` continues `reading` from byte `begin`: the aligned pieces of
// `result` from there (up to `key`), then the rest of `key` in kana. All
// kana if `begin` cuts a kanji run.
ZenzModel::GreedyResult SliceFromReading(const std::string& reading,
                                         const ZenzModel::GreedyResult& result,
                                         size_t begin, const std::string& key) {
  ZenzModel::GreedyResult out;
  std::vector<std::string> chars;
  for (absl::string_view rest = reading; !rest.empty();) {
    size_t n = 0;
    Util::Utf8ToCodepoint(rest, &n);
    n = std::max<size_t>(n, 1);
    chars.emplace_back(rest.substr(0, n));
    rest.remove_prefix(n);
  }
  size_t key_bytes = 0;  // of `key` covered by `out`
  if (const std::optional<std::vector<AlignedSpan>> pieces =
          AlignToSpans(reading, result.value, chars)) {
    size_t bytes = 0, value_chars = 0;
    bool started = false;
    for (const AlignedSpan& p : *pieces) {
      const size_t n = Util::CharsLen(p.value);
      if (bytes == begin) started = true;
      if (started) {
        if (key_bytes + p.key.size() > key.size() ||
            key.compare(key_bytes, p.key.size(), p.key) != 0) {
          break;
        }
        out.value += p.value;
        for (size_t i = 0; i < n; ++i) {
          out.char_probs.push_back(value_chars + i < result.char_probs.size()
                                       ? result.char_probs[value_chars + i]
                                       : 1.0);
          out.unwritten.push_back(Unwritten(result, value_chars + i));
          out.applied.push_back(AppliedAt(result, value_chars + i));
        }
        key_bytes += p.key.size();
      }
      bytes += p.key.size();
      value_chars += n;
    }
    if (!started) {
      out = {};
      key_bytes = 0;
    }
  }
  const absl::string_view kana = absl::string_view(key).substr(key_bytes);
  out.value.append(kana);
  out.char_probs.resize(out.char_probs.size() + Util::CharsLen(kana), 1.0);
  out.unwritten.resize(Util::CharsLen(out.value), true);
  FinishApplied(out);
  return out;
}

}  // namespace

struct ZenzSupplementalModel::Async {
  struct Job {
    std::string left, right, key;
    // Mozc's conversion of the key: where the learned bias's dictionary
    // words apply (a result is for these too).
    std::vector<MozcSegment> segments;
    bool operator==(const Job&) const = default;
  };

  absl::Mutex mutex;
  std::function<void()> callback ABSL_GUARDED_BY(mutex);
  std::optional<Job> pending ABSL_GUARDED_BY(mutex);
  // The latest finished result and its input.
  std::optional<Job> done_job ABSL_GUARDED_BY(mutex);
  ZenzModel::GreedyResult done ABSL_GUARDED_BY(mutex);
  bool stop ABSL_GUARDED_BY(mutex) = false;
  std::atomic<bool> cancel{false};
  // The decode running (since when), and how long decodes take (a moving
  // average), for not cancelling one that is well under way.
  bool running ABSL_GUARDED_BY(mutex) = false;
  Job running_job ABSL_GUARDED_BY(mutex);
  std::chrono::steady_clock::time_point running_since ABSL_GUARDED_BY(mutex);
  double decode_ms ABSL_GUARDED_BY(mutex) = 0;
  std::thread worker;
  std::optional<CompletionJob> completion ABSL_GUARDED_BY(mutex);
  // The input whose Space conversion is computed ahead (the latest
  // keystroke decode's), when there is nothing else to do.
  std::optional<Job> speculation ABSL_GUARDED_BY(mutex);
  // Whether the latest keystroke's session wants it
  // (SpeculationRequested).
  std::atomic<bool> speculate{false};
  // Decodes of readings before a spoken part (not the one being typed).
  std::deque<std::pair<Job, ZenzModel::GreedyResult>> memo
      ABSL_GUARDED_BY(mutex);
  // The latest finished background decodes, newest first.
  std::deque<std::pair<Job, ZenzModel::GreedyResult>> recent
      ABSL_GUARDED_BY(mutex);
  // Comparisons of a user word with zenz's word (KeepUserWords): waiting
  // ones, newest first, all for the newest prompt (at most kMaxCompares);
  // and the results (whether zenz wins), newest first (at most
  // kMaxCompared). Their keys are the whole prompt and both sentences, so
  // an edit anywhere (before the word too) never reuses a result.
  static constexpr size_t kMaxCompares = 4;
  static constexpr size_t kMaxCompared = 32;
  std::deque<CompareJob> compares ABSL_GUARDED_BY(mutex);
  std::deque<std::pair<CompareJob, bool>> compared ABSL_GUARDED_BY(mutex);
  // The latest decision for a word at a place (CompareJob::left, start,
  // word_key, zenz_word, user_word), the answer while a comparison of the
  // sentence typed on is made; and the two words' scores on their own,
  // which do not depend on the context (zenz_word's minus user_word's).
  // Newest first, at most kMaxCompared each.
  std::deque<std::pair<CompareJob, bool>> decided ABSL_GUARDED_BY(mutex);
  std::deque<std::pair<CompareJob, double>> priors ABSL_GUARDED_BY(mutex);
  // Counts ClearCache calls: a decode that started before the latest one
  // is not remembered.
  int generation ABSL_GUARDED_BY(mutex) = 0;

};

ZenzSupplementalModel::ZenzSupplementalModel(std::unique_ptr<ZenzModel> model,
                                             const Options& options)
    : options_(options), async_(std::make_unique<Async>()) {
  if (model) SetModel(std::move(model));
}

void ZenzSupplementalModel::SetModel(std::unique_ptr<ZenzModel> model) {
  owned_model_ = std::move(model);
  model_.store(owned_model_.get(), std::memory_order_release);
}

ZenzSupplementalModel::~ZenzSupplementalModel() {
  {
    absl::MutexLock lock(async_->mutex);
    async_->stop = true;
    async_->callback = nullptr;
  }
  async_->cancel = true;
  // A model still loading is waited for (it cannot be cut short); then no
  // worker starts (stop).
  if (loader_.joinable()) loader_.join();
  if (async_->worker.joinable()) async_->worker.join();
}

void ZenzSupplementalModel::StopBackground() {
  std::optional<CompletionJob> completion;
  {
    absl::MutexLock lock(async_->mutex);
    async_->stop = true;
    async_->callback = nullptr;
    async_->pending.reset();
    async_->compares.clear();
    async_->speculation.reset();
    completion = std::move(async_->completion);
    async_->completion.reset();
  }
  // The decode running (the warm-up's too) stops at its next check.
  async_->cancel = true;
  if (completion.has_value()) completion->done(Completion());
}

void ZenzSupplementalModel::SetUpdateCallback(std::function<void()> callback) {
  absl::MutexLock lock(async_->mutex);
  if (async_->stop) return;
  async_->callback = std::move(callback);
  if (async_->callback && !async_->worker.joinable() && model()) {
    async_->worker = std::thread([this] { WorkerLoop(); });
  }
}

bool ZenzSupplementalModel::IsBackgroundBusy() const {
  absl::MutexLock lock(async_->mutex);
  return async_->running || async_->pending.has_value();
}

void ZenzSupplementalModel::WorkerLoop() {
  Async& a = *async_;
  // First the model's warm-up, which gives way to the first request: a
  // keystroke for the worker cancels it, a call from another thread
  // preempts it.
  model()->WarmUp(options_.beam_width, &a.cancel);
  while (true) {
    Async::Job job;
    int generation = 0;
    std::optional<CompareJob> compare;
    std::optional<CompletionJob> completion;
    std::optional<Async::Job> speculation;
    {
      absl::MutexLock lock(a.mutex);
      auto work = +[](Async* a) ABSL_EXCLUSIVE_LOCKS_REQUIRED(a->mutex) {
        return a->stop || a->pending.has_value() || !a->compares.empty() ||
               a->completion.has_value();
      };
      a.mutex.Await(absl::Condition(
          +[](Async* a) ABSL_EXCLUSIVE_LOCKS_REQUIRED(a->mutex) {
            return a->stop || a->pending.has_value() ||
                   !a->compares.empty() || a->completion.has_value() ||
                   a->speculation.has_value();
          },
          &a));
      if (a.stop) return;
      // Only a speculation: after the delay, unless other work came.
      if (!work(&a) && options_.speculate_delay_ms > 0) {
        a.mutex.AwaitWithTimeout(
            absl::Condition(work, &a),
            absl::Milliseconds(options_.speculate_delay_ms));
        if (a.stop) return;
      }
      if (!work(&a)) {
        // (dropped if turned off since)
        if (a.speculate) speculation = *std::move(a.speculation);
        a.speculation.reset();
        a.cancel = false;
      } else if (!a.pending.has_value()) {
        // Keystrokes first, then comparisons (of what the keystrokes
        // decoded, whose cache they reuse); a completion when there is none.
        if (!a.compares.empty()) {
          compare = std::move(a.compares.front());
          a.compares.pop_front();
        } else {
          completion = *std::move(a.completion);
          a.completion.reset();
        }
        a.cancel = false;
      }
    }
    if (compare.has_value()) {
      CompareNow(*compare);  // remembers the result
      compare.reset();
      std::function<void()> callback;
      {
        absl::MutexLock lock(a.mutex);
        callback = a.callback;
      }
      if (callback) callback();
      continue;
    }
    if (completion.has_value()) {
      RunCompletion(*std::move(completion));
      completion.reset();
      continue;
    }
    if (speculation.has_value()) {
      // Gives way to any other model call and to the next keystroke (which
      // cancels); what it did is kept for Space, or for the next try.
      model()->SpeculateConvert(speculation->left, speculation->right,
                               speculation->key,
                               options_.prediction_beam_width, &a.cancel,
                               speculation->segments);
      continue;
    }
    {
      absl::MutexLock lock(a.mutex);
      if (!a.pending.has_value()) continue;
      job = *std::move(a.pending);
      a.pending.reset();
      a.cancel = false;
      // In the same lock: never seen idle between waiting and running.
      a.running = true;
      a.running_job = job;
      a.running_since = std::chrono::steady_clock::now();
      generation = a.generation;
    }
    ZenzModel::GreedyResult result = model()->ConvertGreedy(
        job.left, job.right, job.key, &a.cancel, job.segments);
    std::function<void()> callback;
    {
      absl::MutexLock lock(a.mutex);
      a.running = false;
      // Decoded before ClearCache: again, unless a newer job waits.
      if (generation != a.generation) {
        if (!a.pending.has_value()) a.pending = std::move(job);
        continue;
      }
      // Cancelled (an input zenz refuses is remembered: asked again, it
      // gives the same answer at once).
      if (result.value.empty() && !result.refused) continue;
      const double ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - a.running_since)
                            .count();
      if (!result.refused) {
        a.decode_ms = a.decode_ms == 0 ? ms : 0.7 * a.decode_ms + 0.3 * ms;
      }
      // Kept even if a newer job waits: a recent result (e.g. for the cut a
      // little before) still helps until the newer one is done.
      a.done_job = std::move(job);
      a.done = std::move(result);
      a.recent.emplace_front(*a.done_job, a.done);
      if (a.recent.size() > 8) a.recent.pop_back();
      if (options_.speculate_space && a.speculate) {
        a.speculation = *a.done_job;
      }
      callback = a.callback;
    }
    if (callback) callback();
  }
}

std::optional<ZenzSupplementalModel::GapMeasure>
ZenzSupplementalModel::MeasureGap(absl::string_view left_context,
                                  absl::string_view reading,
                                  absl::string_view a,
                                  absl::string_view b) const {
  ZenzModel* const m = model();
  if (m == nullptr || m->identity() == 0) return std::nullopt;
  const std::vector<std::string> values = {std::string(a), std::string(b)};
  const std::vector<double> scores =
      m->ScoreTails(left_context, "", reading, values);
  if (scores.size() != 2 || !std::isfinite(scores[0]) ||
      !std::isfinite(scores[1])) {
    return std::nullopt;
  }
  return GapMeasure{scores[0] - scores[1], m->identity()};
}

void ZenzSupplementalModel::RequestCompletion(
    std::string left_context, std::string reading, std::string display,
    std::function<void(Completion)> done, std::optional<double> threshold) {
  if (!model()) return;
  absl::MutexLock lock(async_->mutex);
  // Out of use (StopBackground): no answer, as without a model (`done` is
  // not called here: the caller may hold what it locks).
  if (async_->stop) return;
  if (!async_->worker.joinable()) {
    async_->worker = std::thread([this] { WorkerLoop(); });
  }
  async_->completion = CompletionJob{
      std::move(left_context), std::move(reading), std::move(display),
      std::move(done), threshold.value_or(options_.completion_threshold)};
}

void ZenzSupplementalModel::RunCompletion(CompletionJob job) const {
  Completion completion;
  const ZenzModel::Prediction p = model()->PredictReading(
      job.left, job.reading, options_.completion_max_chars, &async_->cancel);
  // Only punctuation is no completion.
  const bool words = std::any_of(
      p.reading.begin(), p.reading.end(),
      [](char c) { return static_cast<unsigned char>(c) >= 0x80; }) &&
      p.reading != "、" && p.reading != "。";
  if (words && p.prob >= job.threshold) {
    const ZenzModel::GreedyResult g = model()->ConvertGreedy(
        job.left + job.display, "", p.reading, &async_->cancel);
    if (!g.value.empty()) {
      completion = {p.reading, g.value, p.prob};
    }
  }
  {
    absl::MutexLock lock(async_->mutex);
    if (async_->completion.has_value()) return;  // a newer request
  }
  job.done(std::move(completion));
}

void ZenzSupplementalModel::ClearCache() {
  Async& a = *async_;
  absl::MutexLock lock(a.mutex);
  ++a.generation;
  a.done_job.reset();
  a.done = {};
  a.recent.clear();
  a.memo.clear();
  a.speculation.reset();
}

void ZenzSupplementalModel::SetLearnedBias(
    std::shared_ptr<const LearnedBias> bias) {
  ZenzModel* loaded;
  {
    absl::MutexLock lock(async_->mutex);
    learned_bias_ = bias;
    loaded = model();
  }
  // (ZenzModel::SetLearnedBias may wait for a decode: not under the lock.)
  if (loaded != nullptr) loaded->SetLearnedBias(std::move(bias));
}

std::shared_ptr<const LearnedBias> ZenzSupplementalModel::learned_bias()
    const {
  absl::MutexLock lock(async_->mutex);
  return learned_bias_;
}

void ZenzSupplementalModel::CancelBackground() const {
  absl::MutexLock lock(async_->mutex);
  async_->pending.reset();
  async_->compares.clear();  // for the text before it; asked again if needed
  async_->cancel = true;
}

absl::string_view ZenzSupplementalModel::LeftContext(
    const ConversionRequest& request) {
  // The application's surrounding text; else the text the session
  // committed just before.
  const std::string& preceding = request.context().preceding_text();
  return preceding.empty() ? absl::string_view(request.history_result().value)
                           : absl::string_view(preceding);
}

ZenzModel::GreedyResult ZenzSupplementalModel::KeystrokeGreedy(
    absl::string_view left_context, absl::string_view right_context,
    const std::string& key, const std::vector<MozcSegment>& segments,
    const PieceOf* piece_of, bool no_wait, bool peek) const {
  Async& a = *async_;
  Async::Job job{std::string(left_context), std::string(right_context), key,
                 segments};
  int generation = 0;
  {
    absl::MutexLock lock(a.mutex);
    generation = a.generation;
    if (a.callback) {
      if (a.done_job == job) return a.done;
      if (peek) {
        // Only what is decoded already; nothing started or stopped.
        for (const auto& [recent_job, recent] : a.recent) {
          if (recent_job == job) return recent;
        }
        return ZenzModel::GreedyResult();
      }
      // Appended to the reading: show the last result plus the new kana now
      // and decode in the background.
      if (a.done_job.has_value() && a.done_job->left == job.left &&
          a.done_job->right == job.right &&
          key.size() > a.done_job->key.size() &&
          absl::StartsWith(key, a.done_job->key)) {
        ZenzModel::GreedyResult interim = a.done;
        const absl::string_view added =
            absl::string_view(key).substr(a.done_job->key.size());
        interim.unwritten.resize(Util::CharsLen(interim.value), false);
        interim.value.append(added);
        interim.char_probs.resize(interim.char_probs.size() +
                                      Util::CharsLen(added),
                                  1.0);
        interim.unwritten.resize(Util::CharsLen(interim.value), true);
        FinishApplied(interim);
        a.pending = std::move(job);
        a.cancel = true;  // the running decode is outdated
        return interim;
      }
      // Deleted from the end: show the last result cut at the new end of the
      // reading (a span cut inside a kanji run is shown in kana) and decode in
      // the background.
      if (a.done_job.has_value() && a.done_job->left == job.left &&
          a.done_job->right == job.right &&
          key.size() < a.done_job->key.size() &&
          !key.empty() && absl::StartsWith(a.done_job->key, key)) {
        if (std::optional<ZenzModel::GreedyResult> interim =
                TruncateToReading(a.done_job->key, a.done, key)) {
          a.pending = std::move(job);
          a.cancel = true;
          return *std::move(interim);
        }
      }
      // Just cut off (long input): the new last piece of what was decoded
      // as a whole. Show its part of the last result (or its kana) and
      // decode it in the background, as when typing.
      if (piece_of != nullptr && a.done_job.has_value() &&
          a.done_job->right == job.right) {
        for (const auto& [left, reading] : piece_of->earlier) {
          if (a.done_job->left != left ||
              !absl::StartsWith(a.done_job->key, reading)) {
            continue;
          }
          ZenzModel::GreedyResult interim =
              SliceFromReading(a.done_job->key, a.done, reading.size(), key);
          a.pending = std::move(job);
          a.cancel = true;
          return interim;
        }
      }
      if (no_wait) {
        // Only in the background; the caller shows what it has. A recent
        // result for this exact job is used as is.
        for (const auto& [recent_job, recent] : a.recent) {
          if (recent_job == job) return recent;
        }
        // Already being decoded: its result comes.
        if (a.running && a.running_job == job) {
          a.pending.reset();
          return ZenzModel::GreedyResult();
        }
        // The newest job waits for the running one, unless that has only
        // just begun (then it is replaced at once): results keep coming
        // while the cut moves, and none is thrown away late.
        a.pending = std::move(job);
        const double elapsed =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - a.running_since)
                .count();
        if (a.running && elapsed < a.decode_ms / 2) a.cancel = true;
        return ZenzModel::GreedyResult();
      }
      // Anything else: decode now (after stopping the background).
      a.pending.reset();
      a.cancel = true;
    }
  }
  ZenzModel::GreedyResult result = model()->ConvertGreedy(
      left_context, right_context, key, nullptr, segments);
  absl::MutexLock lock(a.mutex);
  if (a.callback && generation == a.generation &&
      (!result.value.empty() || result.refused)) {
    a.done_job = std::move(job);
    a.done = result;
  }
  return result;
}

ZenzModel::GreedyResult ZenzSupplementalModel::CachedGreedy(
    absl::string_view left_context, absl::string_view right_context,
    const std::string& key, const std::vector<MozcSegment>& segments,
    const bool only_cached) const {
  Async& a = *async_;
  Async::Job job{std::string(left_context), std::string(right_context), key,
                 segments};
  int generation = 0;
  {
    absl::MutexLock lock(a.mutex);
    generation = a.generation;
    if (a.done_job == job) return a.done;
    for (const auto& [memo_job, result] : a.memo) {
      if (memo_job == job) return result;
    }
    // A piece just cut off the one being typed (long input): its conversion
    // is the start of the last result, no need to decode it again.
    if (a.done_job.has_value() && a.done_job->left == job.left &&
        a.done_job->right == job.right &&
        a.done_job->key.size() > key.size() &&
        absl::StartsWith(a.done_job->key, key)) {
      if (std::optional<ZenzModel::GreedyResult> cut =
              TruncateToReading(a.done_job->key, a.done, key);
          cut.has_value() && cut->value.size() >= key.size() / 2) {
        a.memo.emplace_back(job, *cut);
        if (a.memo.size() > 32) a.memo.pop_front();
        return *std::move(cut);
      }
    }
  }
  if (only_cached) return ZenzModel::GreedyResult();
  ZenzModel::GreedyResult result = model()->ConvertGreedy(
      left_context, right_context, key, nullptr, segments);
  absl::MutexLock lock(a.mutex);
  if (generation == a.generation && (!result.value.empty() || result.refused)) {
    a.memo.emplace_back(std::move(job), result);
    if (a.memo.size() > 32) a.memo.pop_front();
  }
  return result;
}

std::unique_ptr<ZenzSupplementalModel> ZenzSupplementalModel::CreateLoading(
    ModelLoader loader, const Options& options) {
  auto zenz = std::make_unique<ZenzSupplementalModel>(nullptr, options);
  ZenzSupplementalModel* self = zenz.get();
  zenz->loader_ = std::thread([self, loader = std::move(loader)] {
    const auto start = std::chrono::steady_clock::now();
    absl::StatusOr<std::unique_ptr<ZenzModel>> model = loader();
    if (!model.ok() || *model == nullptr) {
      LOG(WARNING) << "zenz disabled: "
                   << (model.ok() ? absl::InternalError("no model")
                                  : model.status());
      return;
    }
    absl::MutexLock lock(self->async_->mutex);
    if (self->async_->stop) return;  // being destroyed (the model with it)
    // The learned bias set while it loaded (nothing decodes with it yet).
    if (self->learned_bias_ != nullptr) {
      (*model)->SetLearnedBias(self->learned_bias_);
    }
    self->SetModel(*std::move(model));
    LOG(INFO) << "zenz: model loaded in the background in "
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - start)
                     .count()
              << " ms";
    // The worker, if it was wanted while loading.
    if ((self->async_->callback || self->async_->completion.has_value()) &&
        !self->async_->worker.joinable()) {
      self->async_->worker = std::thread([self] { self->WorkerLoop(); });
    }
  });
  return zenz;
}

std::unique_ptr<ZenzSupplementalModel>
ZenzSupplementalModel::CreateFromFileLoading(
    const std::string& gguf_path, const ZenzModel::Options& model_options,
    const Options& options) {
  return CreateLoading(
      [gguf_path, model_options] {
        return ZenzModel::Create(gguf_path, model_options);
      },
      options);
}

std::unique_ptr<ZenzSupplementalModel> ZenzSupplementalModel::CreateFromFile(
    const std::string& gguf_path, const ZenzModel::Options& model_options,
    const Options& options) {
  absl::StatusOr<std::unique_ptr<ZenzModel>> model =
      ZenzModel::Create(gguf_path, model_options);
  if (!model.ok()) {
    LOG(WARNING) << "zenz disabled: " << model.status();
    return nullptr;
  }
  return std::make_unique<ZenzSupplementalModel>(*std::move(model), options);
}

namespace {

bool IsHiragana(absl::string_view s) {
  return Util::GetScriptType(s) == Util::HIRAGANA;
}

using Aligned = ZenzSupplementalModel::Aligned;

// `span` as a span the model did not write (zenz_learning.md §2).
void MarkUnwritten(AlignedSpan& span) {
  span.unwritten.assign(Util::CharsLen(span.value), true);
}

// The characters of `a`'s spans the model did not write (empty: none).
std::vector<bool> UnwrittenOf(const Aligned& a) {
  std::vector<bool> unwritten;
  bool any = false;
  for (const AlignedSpan& s : a.spans) {
    const size_t length = Util::CharsLen(s.value);
    for (size_t i = 0; i < length; ++i) {
      const bool u = i < s.unwritten.size() && s.unwritten[i];
      unwritten.push_back(u);
      any = any || u;
    }
  }
  if (!any) unwritten.clear();
  return unwritten;
}

// What wrote each character of `a`'s spans (empty: nothing but the model).
std::vector<AppliedRef> AppliedOf(const Aligned& a) {
  std::vector<AppliedRef> applied;
  bool any = false;
  for (const AlignedSpan& s : a.spans) {
    const size_t length = Util::CharsLen(s.value);
    for (size_t i = 0; i < length; ++i) {
      applied.push_back(i < s.applied.size() ? s.applied[i] : nullptr);
      any = any || applied.back() != nullptr;
    }
  }
  if (!any) applied.clear();
  return applied;
}

prediction::Result MakeResult(const prediction::Result& base,
                              const std::string& key, const Aligned& a) {
  converter::InnerSegmentBoundaryBuilder builder;
  for (const AlignedSpan& s : a.spans) {
    builder.Add(s.key.size(), s.value.size(), s.key.size(), s.value.size());
  }
  prediction::Result r = base;
  r.key = key;
  r.value = a.value;
  r.inner_segment_boundary = builder.Build(key, a.value);
  r.attributes |= converter::Attribute::SUPPLEMENTAL_MODEL;
  r.model_unwritten = UnwrittenOf(a);
  r.applied = AppliedOf(a);
  r.post_correction_prob = a.prob;
  r.cost = base.cost - 1;
  return r;
}

// Top conversion with the spans that the beam does not agree on (probability
// share below `threshold`) replaced by their reading.
Aligned GateBySpan(const std::string& key, const std::vector<Aligned>& beam,
                   double threshold, absl::string_view preedit) {
  const Aligned& top = beam.front();
  std::vector<std::string> top_keys;
  for (const AlignedSpan& s : top.spans) top_keys.push_back(s.key);
  std::vector<double> agree(top.spans.size(), 0.0);
  double total = 0;
  for (const Aligned& c : beam) {
    const std::optional<std::vector<AlignedSpan>> spans =
        AlignToSpans(key, c.value, top_keys);
    const bool aligned = spans.has_value() && spans->size() == top.spans.size();
    // Where the top has spans a learned surface wrote, the others agree
    // among the candidates that have them too: the model's probabilities
    // are those of its own choice, which the correction overruled (§6).
    bool same_learned = true;
    for (size_t k = 0; k < top.spans.size(); ++k) {
      if (!top.spans[k].learned) continue;
      same_learned = same_learned && aligned &&
                     (*spans)[k].value == top.spans[k].value;
    }
    if (!same_learned) continue;
    total += c.prob;
    if (!aligned) continue;
    for (size_t k = 0; k < spans->size(); ++k) {
      if ((*spans)[k].value == top.spans[k].value) agree[k] += c.prob;
    }
  }
  Aligned gated{.prob = top.prob};
  for (size_t k = 0; k < top.spans.size(); ++k) {
    const AlignedSpan& s = top.spans[k];
    // A span a learned surface wrote is kept: the beam's probabilities are
    // the model's own, the user's correction is not in them (§6).
    const bool keep = IsHiragana(s.value) || s.learned ||
                      (total > 0 && agree[k] / total >= threshold);
    // A span left in kana is written as the preedit shows it ("？", not
    // the query's "?"), and not by the model.
    AlignedSpan g = s;
    if (!keep) {
      g.value = MatchSymbolForms(s.key, preedit);
      MarkUnwritten(g);
    }
    gated.spans.push_back(std::move(g));
    gated.value += gated.spans.back().value;
  }
  return gated;
}

}  // namespace

namespace {

std::vector<std::string> SplitChars(absl::string_view s) {
  std::vector<std::string> chars;
  for (absl::string_view c : Utf8AsChars(s)) chars.emplace_back(c);
  return chars;
}

std::string JoinChars(const std::vector<std::string>& chars, size_t begin,
                      size_t end) {
  std::string s;
  for (size_t i = begin; i < end && i < chars.size(); ++i) s += chars[i];
  return s;
}

// A reading as the query has it: the composer's query has the ASCII in
// half-width and the punctuation next to numbers rewritten ("、" -> "，"), but
// a voice result's reading is as the recognizer delivered it. The two are
// the same text for the match of a spoken block with the key.
std::string AsQuery(const absl::string_view reading) {
  std::string half = japanese::FullWidthAsciiToHalfWidthAscii(reading);
  std::string out;
  for (const absl::string_view c : Utf8AsChars(half)) {
    if (c == "、") {
      out += ",";
    } else if (c == "。") {
      out += ".";
    } else if (c == "ー" || c == "−") {
      out += "-";
    } else {
      out.append(c.data(), c.size());
    }
  }
  return out;
}

// The parts of the reading: typed (converted by zenz) or spoken (shown as
// recognized), a voice result's block each (voice_segments.md §5 ④).
struct Piece {
  size_t begin = 0, end = 0;  // in characters of the key
  std::optional<std::string> spoken;
  // A completion: the model's continuation (D13: written by the model).
  bool by_model = false;
};

std::vector<Piece> SplitBySpoken(
    const std::vector<std::string>& key_chars,
    const std::vector<composer::SpokenSpan>& spans) {
  std::vector<Piece> pieces;
  size_t pos = 0;
  for (const composer::SpokenSpan& span : spans) {
    const bool completion =
        span.source == composer::SpokenSpan::Source::kCompletion;
    // Its blocks (one if it has none), as long as the reading has them.
    std::vector<std::pair<std::string, std::string>> blocks;
    for (const live::VoiceSegment& segment : span.segments) {
      blocks.emplace_back(segment.reading, segment.surface);
    }
    if (blocks.empty()) blocks.emplace_back(span.reading, span.value);
    size_t at = span.start;
    for (const auto& [reading, surface] : blocks) {
      const size_t len = Util::CharsLen(reading);
      if (at < pos || at >= key_chars.size()) break;
      const size_t end = std::min(at + len, key_chars.size());
      const std::string here = JoinChars(key_chars, at, end);
      std::string value = surface;
      if (here != reading && AsQuery(here) != AsQuery(reading)) {
        // Deleted from the end into the block: the recognized text cut at
        // the new end (a cut inside a kanji run leaves its kana).
        if (end != key_chars.size() || !absl::StartsWith(reading, here)) {
          break;
        }
        const std::optional<ZenzModel::GreedyResult> cut = TruncateToReading(
            reading, ZenzModel::GreedyResult{.value = surface}, here);
        if (!cut.has_value()) break;
        value = cut->value;
      }
      if (at > pos) pieces.push_back({pos, at, std::nullopt});
      pieces.push_back({at, end, std::move(value), completion});
      pos = end;
      at += len;
    }
  }
  if (pos < key_chars.size()) pieces.push_back({pos, key_chars.size(), {}});
  return pieces;
}

// Long input: typed pieces are also cut after the end of a sentence, and
// after a comma with at least kMinCommaTail characters following, so that
// each keystroke decodes only the last piece (the earlier ones are
// remembered). On JSUT (experiments/live:chunk_eval_main, zenz-v3.2-small)
// cutting after 。！？ loses nothing (three sentences joined: CER 5.56% vs
// 5.64% whole; noise is about 0.2) and halves the decode time (median 219 ->
// 115 ms on a Ryzen 7 7840HS); cutting after every 、 loses some (5.99%), with 30
// characters following little (5.92%).
constexpr size_t kMinCommaTail = 30;

std::vector<Piece> CutLongPieces(const std::vector<std::string>& key_chars,
                                 std::vector<Piece> pieces) {
  std::vector<Piece> out;
  for (Piece& piece : pieces) {
    if (piece.spoken.has_value()) {
      out.push_back(std::move(piece));
      continue;
    }
    size_t begin = piece.begin;
    for (size_t i = piece.begin; i + 1 < piece.end; ++i) {
      const std::string& c = key_chars[i];
      const bool end = c == "。" || c == "．" || c == "！" || c == "？" ||
                       c == "!" || c == "?";
      const bool comma = c == "、" || c == "，" || c == ",";
      if (end || (comma && key_chars.size() - (i + 1) >= kMinCommaTail)) {
        out.push_back({begin, i + 1, std::nullopt});
        begin = i + 1;
      }
    }
    out.push_back({begin, piece.end, std::nullopt});
  }
  return out;
}

bool HasSpoken(const std::vector<Piece>& pieces) {
  return std::any_of(pieces.begin(), pieces.end(),
                     [](const Piece& p) { return p.spoken.has_value(); });
}

// A typed piece zenz has no result for (yet), next to spoken text: Mozc's
// segments that lie within the piece as Mozc converted them, the rest as
// its reading. (Mozc's result for the whole reading would convert the
// spoken text again.)
std::vector<AlignedSpan> BasePiece(const std::vector<std::string>& key_chars,
                                   const prediction::Result& base,
                                   const Piece& piece) {
  std::vector<AlignedSpan> spans;
  auto kana = [&](size_t begin, size_t end) {
    if (begin < end) {
      const std::string k = JoinChars(key_chars, begin, end);
      spans.push_back({k, k});
      MarkUnwritten(spans.back());
    }
  };
  size_t pos = 0;     // in characters of the key, where Mozc's segment begins
  size_t done = piece.begin;  // what the spans cover
  for (const auto& seg : base.inner_segments()) {
    const size_t len = Util::CharsLen(seg.GetKey());
    const size_t end = pos + len;
    if (pos >= done && end <= piece.end && len > 0 &&
        JoinChars(key_chars, pos, end) == seg.GetKey()) {
      kana(done, pos);
      spans.push_back({std::string(seg.GetKey()), std::string(seg.GetValue())});
      MarkUnwritten(spans.back());
      done = end;
    }
    pos = end;
  }
  kana(done, piece.end);
  return spans;
}

// The span keys within [begin, end) (spans crossing the ends are cut).
std::vector<std::string> SpanKeysIn(const std::vector<std::string>& key_chars,
                                    const std::vector<std::string>& span_keys,
                                    size_t begin, size_t end) {
  std::vector<std::string> keys;
  size_t pos = 0;
  for (const std::string& span : span_keys) {
    const size_t span_end = pos + Util::CharsLen(span);
    const size_t b = std::max(pos, begin), e = std::min(span_end, end);
    if (b < e) keys.push_back(JoinChars(key_chars, b, e));
    pos = span_end;
  }
  if (keys.empty() && begin < end) {
    keys.push_back(JoinChars(key_chars, begin, end));
  }
  return keys;
}

// The segments that start within [begin, end) (characters), from there.
std::vector<MozcSegment> SegmentsIn(const std::vector<MozcSegment>& segments,
                                    size_t begin, size_t end) {
  std::vector<MozcSegment> in;
  for (const MozcSegment& s : segments) {
    if (s.start >= begin && s.start < end) {
      in.push_back({s.start - begin, s.content_key});
    }
  }
  return in;
}

}  // namespace

std::vector<MozcSegment> ZenzSupplementalModel::MozcSegments(
    const prediction::Result& base) {
  std::vector<MozcSegment> segments;
  size_t pos = 0;  // in characters of the key
  for (const auto& seg : base.inner_segments()) {
    const absl::string_view content_key = seg.GetContentKey();
    if (!content_key.empty()) {
      segments.push_back({pos, std::string(content_key)});
    }
    pos += Util::CharsLen(seg.GetKey());
  }
  return segments;
}

bool ZenzSupplementalModel::AgreesWithReading(
    const std::vector<AlignedSpan>& spans) const {
  if (dictionary_ == nullptr) return true;
  const ReadsAs reads_as = [this](absl::string_view value,
                                  absl::string_view key) {
    std::string memo_key = absl::StrCat(value, "\t", key);
    {
      absl::MutexLock lock(reading_mutex_);
      const auto it = readings_.find(memo_key);
      if (it != readings_.end()) return it->second;
    }
    const bool reads = DictionaryReads(*dictionary_, value, key);
    absl::MutexLock lock(reading_mutex_);
    if (readings_.size() >= 1024) readings_.clear();
    readings_.emplace(std::move(memo_key), reads);
    return reads;
  };
  return ReadsAsKeys(spans, reads_as);
}

bool ZenzSupplementalModel::AppendTypedPiece(
    ZenzModel::GreedyResult g, const std::string& key,
    const std::vector<std::string>& span_keys, absl::string_view preedit,
    Aligned& top, Aligned& gated) const {
  if (g.value.empty()) return false;
  // Strip punctuation that was not typed (with its probabilities).
  const std::string stripped = StripAddedPunctuation(key, g.value);
  g.char_probs.resize(Util::CharsLen(stripped));
  if (!g.unwritten.empty()) g.unwritten.resize(Util::CharsLen(stripped));
  if (!g.applied.empty()) g.applied.resize(Util::CharsLen(stripped));
  g.value = stripped;
  if (g.value.empty()) return false;
  std::optional<std::vector<AlignedSpan>> spans =
      AlignToSpans(key, g.value, span_keys);
  if (!spans.has_value() || spans->empty()) return false;
  // Written past the reading (機種機 for きしゅ): not a conversion of it.
  if (!AgreesWithReading(*spans)) return false;
  size_t pos = 0;  // character offset in g.value
  for (AlignedSpan& s : *spans) {
    const size_t len = Util::CharsLen(s.value);
    double conf = 1.0;       // the model's own, for the score
    double span_conf = 1.0;  // for the gate
    for (size_t i = pos; i < pos + len && i < g.char_probs.size(); ++i) {
      conf *= g.char_probs[i];
      // What a learned surface wrote is the user's correction, not the
      // model's guess: its probability (with the bias off) does not count
      // against the span (§6); the score stays the model's own.
      if (AppliedAt(g, i) != nullptr) {
        s.learned = true;
        s.applied.resize(len);
        s.applied[i - pos] = g.applied[i];
      } else {
        span_conf *= g.char_probs[i];
      }
    }
    // The characters an interim result has from the input, not the model.
    for (size_t i = pos; i < pos + len && i < g.unwritten.size(); ++i) {
      if (!g.unwritten[i]) continue;
      s.unwritten.resize(len, false);
      s.unwritten[i - pos] = true;
    }
    pos += len;
    top.prob *= conf;
    s.value = MatchSymbolForms(s.value, preedit);
    const bool keep = IsHiragana(s.value) ||
                      span_conf >= options_.span_confidence_threshold;
    AlignedSpan kept = s;
    if (!keep) {
      kept.value = MatchSymbolForms(s.key, preedit);
      MarkUnwritten(kept);
    }
    gated.spans.push_back(std::move(kept));
    gated.value += gated.spans.back().value;
    top.spans.push_back(s);
    top.value += s.value;
  }
  return true;
}

namespace {

// Finds a token with the value, but for those with any of the attributes
// `excluded`.
class HasValue : public dictionary::DictionaryInterface::Callback {
 public:
  explicit HasValue(absl::string_view value,
                    dictionary::Token::AttributesBitfield excluded = 0)
      : value_(value), excluded_(excluded) {}
  ResultType OnToken(absl::string_view, absl::string_view,
                     dictionary::Token token) override {
    if (token.value == value_ && !(token.attributes & excluded_)) {
      found_ = true;
      return TRAVERSE_DONE;
    }
    return TRAVERSE_CONTINUE;
  }
  bool found() const { return found_; }

 private:
  const absl::string_view value_;
  const dictionary::Token::AttributesBitfield excluded_;
  bool found_ = false;
};

}  // namespace

std::vector<composer::SpokenSpan> ZenzSupplementalModel::UserWordSpans(
    const prediction::Result& base) const {
  std::vector<composer::SpokenSpan> spans;
  if (user_dictionary_ == nullptr) return spans;
  // A user word as the content of one of Mozc's segments: Mozc favors user
  // words, and its segments tell where one applies (a reading inside a
  // longer word is left alone). One-character readings are too ambiguous.
  // Words of low priority are not kept (zenz_learning.md §7.5).
  size_t pos = 0;  // in characters of the key
  for (const auto& seg : base.inner_segments()) {
    const absl::string_view content_key = seg.GetContentKey();
    const absl::string_view content_value = seg.GetContentValue();
    if (Util::CharsLen(content_key) >= 2 && content_key != content_value) {
      HasValue callback(content_value,
                        dictionary::Token::USER_PRIORITY_LOW);
      user_dictionary_->LookupExact(content_key, &callback);
      if (callback.found() &&
          !user_dictionary_->IsSuppressedEntry(content_key, content_value)) {
        spans.push_back(
            {pos, std::string(content_key), std::string(content_value)});
      }
    }
    pos += Util::CharsLen(seg.GetKey());
  }
  return spans;
}

bool ZenzSupplementalModel::CompareNow(const CompareJob& job) const {
  Async& a = *async_;
  {
    absl::MutexLock lock(a.mutex);
    for (const auto& [done, zenz_wins] : a.compared) {
      if (done == job) return zenz_wins;
    }
  }
  const std::string values[] = {job.zenz, job.user};
  const std::vector<double> scores =
      model()->ScoreTails(job.left, job.right, job.key, values);
  // The words on their own: the model's preference without the context,
  // computed once for the pair.
  std::optional<double> prior;
  {
    absl::MutexLock lock(a.mutex);
    for (const auto& [words, difference] : a.priors) {
      if (words.SameWords(job)) {
        prior = difference;
        break;
      }
    }
  }
  if (!prior.has_value()) {
    const std::string words[] = {job.zenz_word, job.user_word};
    const std::vector<double> alone =
        model()->ScoreTails("", "", job.word_key, words);
    if (alone.size() == 2) {
      prior = alone[0] - alone[1];
      absl::MutexLock lock(a.mutex);
      a.priors.emplace_front(job, *prior);
      if (a.priors.size() > Async::kMaxCompared) a.priors.pop_back();
    }
  }
  // A failed comparison keeps the user word (and is not tried again).
  const bool zenz_wins = scores.size() == 2 && prior.has_value() &&
                         (scores[0] - scores[1]) - *prior >=
                             options_.user_word_override_margin;
  absl::MutexLock lock(a.mutex);
  a.compared.emplace_front(job, zenz_wins);
  if (a.compared.size() > Async::kMaxCompared) a.compared.pop_back();
  std::erase_if(a.decided, [&](const auto& entry) {
    return entry.first.SamePlace(job);
  });
  a.decided.emplace_front(job, zenz_wins);
  if (a.decided.size() > Async::kMaxCompared) a.decided.pop_back();
  return zenz_wins;
}

void ZenzSupplementalModel::KeepUserWords(const prediction::Result& base,
                                          absl::string_view left_context,
                                          absl::string_view right_context,
                                          const std::string& key,
                                          const bool use_async, Aligned& top,
                                          Aligned& gated) const {
  const std::vector<composer::SpokenSpan> words = UserWordSpans(base);
  if (words.empty()) return;
  // zenz's own sentence, which every comparison is made against.
  const std::string zenz_sentence = top.value;
  // The spans of `top` that get their user word back.
  std::vector<std::pair<size_t, std::string>> kept;
  size_t pos = 0;  // in characters of the key
  size_t next = 0;  // in `words`
  for (const auto& seg : base.inner_segments()) {
    const size_t start = pos;
    pos += Util::CharsLen(seg.GetKey());
    if (next >= words.size() || words[next].start != start) continue;
    ++next;
    // zenz's conversion of exactly this segment (none where zenz's spans
    // cross its boundaries).
    size_t at = 0, k = 0;
    while (k < top.spans.size() && at < start) {
      at += Util::CharsLen(top.spans[k].key);
      ++k;
    }
    if (at != start || k >= top.spans.size() ||
        top.spans[k].key != seg.GetKey() || top.spans[k].fixed) {
      continue;  // also not on spoken text (V6)
    }
    const absl::string_view mozc = seg.GetValue();
    const std::string& zenz = top.spans[k].value;
    if (zenz == mozc) continue;
    // Another word of the reading may win (箸 in context for a registered
    // 橋), by comparing the sentences; the reading in kana (アントロピック
    // for a registered Anthropic, even if the dictionary has it) and words
    // the dictionary does not have for it do not.
    const absl::string_view functional = seg.GetFunctionalValue();
    if (dictionary_ != nullptr && absl::EndsWith(zenz, functional)) {
      const absl::string_view word =
          absl::string_view(zenz).substr(0, zenz.size() - functional.size());
      const absl::string_view content_key = seg.GetContentKey();
      HasValue callback(word);
      if (word != content_key &&
          word != japanese::HiraganaToKatakana(content_key)) {
        dictionary_->LookupExact(content_key, &callback);
      }
      if (callback.found()) {
        // Each user word is compared with zenz's sentence on its own.
        std::string user_sentence;
        for (size_t i = 0; i < top.spans.size(); ++i) {
          user_sentence += i == k ? std::string(mozc) : top.spans[i].value;
        }
        CompareJob job{std::string(left_context),
                       std::string(right_context),
                       key,
                       zenz_sentence,
                       std::move(user_sentence),
                       std::string(content_key),
                       std::string(word),
                       std::string(seg.GetContentValue()),
                       start};
        if (ZenzWins(std::move(job), use_async)) continue;
      }
    }
    kept.emplace_back(k, std::string(mozc));
  }
  if (kept.empty()) return;
  for (const auto& [k, value] : kept) {
    top.spans[k].value = value;
    MarkUnwritten(top.spans[k]);
    if (k < gated.spans.size() && gated.spans[k].key == top.spans[k].key) {
      gated.spans[k].value = value;
      MarkUnwritten(gated.spans[k]);
    }
  }
  top.value.clear();
  for (const AlignedSpan& s : top.spans) top.value += s.value;
  gated.value.clear();
  for (const AlignedSpan& s : gated.spans) gated.value += s.value;
}

std::vector<std::pair<size_t, std::string>>
ZenzSupplementalModel::SuppressedSpans(const prediction::Result& base,
                                       const Aligned& conversion) const {
  std::vector<std::pair<size_t, std::string>> found;
  if (user_dictionary_ == nullptr ||
      !user_dictionary_->HasSuppressedEntries()) {
    return found;
  }
  // Mozc's segments by their start (in characters of the key); zenz's spans
  // are made of whole segments (AlignToSpans merges them).
  struct Segment {
    size_t start, end;
    std::string value, content_key;
  };
  std::vector<Segment> segments;
  size_t pos = 0;
  for (const auto& seg : base.inner_segments()) {
    const size_t start = pos;
    pos += Util::CharsLen(seg.GetKey());
    segments.push_back({start, pos, std::string(seg.GetValue()),
                        std::string(seg.GetContentKey())});
  }
  size_t start = 0;
  for (size_t k = 0; k < conversion.spans.size(); ++k) {
    const AlignedSpan& span = conversion.spans[k];
    const size_t end = start + Util::CharsLen(span.key);
    if (span.fixed) {
      start = end;  // spoken text stays as recognized (D6)
      continue;
    }
    // The segments the span covers (none if not on their boundaries).
    auto first = std::find_if(segments.begin(), segments.end(),
                              [&](const Segment& s) { return s.start == start; });
    auto last = std::find_if(segments.begin(), segments.end(),
                             [&](const Segment& s) { return s.end == end; });
    start = end;
    if (first == segments.end() || last == segments.end() || last < first) {
      continue;
    }
    // As the converter's candidate filter: the whole span, or the content
    // word of a segment in it (zenz may join segments: 橋の上から), any part
    // of the span's value with the content reading (the dictionary's
    // lookups leave suppression words out, so they cannot be listed).
    bool suppressed = user_dictionary_->IsSuppressedEntry(span.key, span.value);
    const std::vector<std::string> chars = SplitChars(span.value);
    for (auto it = first; !suppressed && it <= last; ++it) {
      for (size_t b = 0; !suppressed && b < chars.size(); ++b) {
        std::string word;
        for (size_t e = b; !suppressed && e < chars.size(); ++e) {
          word += chars[e];
          suppressed = user_dictionary_->IsSuppressedEntry(it->content_key,
                                                           word);
        }
      }
    }
    if (!suppressed) continue;
    // Mozc's conversion of these segments, whose candidates were filtered.
    std::string mozc;
    for (auto it = first; it <= last; ++it) mozc += it->value;
    found.emplace_back(k, std::move(mozc));
  }
  return found;
}

void ZenzSupplementalModel::DropSuppressedWords(const prediction::Result& base,
                                                Aligned& top,
                                                Aligned& gated) const {
  const std::vector<std::pair<size_t, std::string>> suppressed =
      SuppressedSpans(base, top);
  if (suppressed.empty()) return;
  for (const auto& [k, mozc] : suppressed) {
    top.spans[k].value = mozc;
    MarkUnwritten(top.spans[k]);
    if (k < gated.spans.size() && gated.spans[k].key == top.spans[k].key) {
      gated.spans[k].value = mozc;
      MarkUnwritten(gated.spans[k]);
    }
  }
  top.value.clear();
  for (const AlignedSpan& s : top.spans) top.value += s.value;
  gated.value.clear();
  for (const AlignedSpan& s : gated.spans) gated.value += s.value;
}

bool ZenzSupplementalModel::ZenzWins(CompareJob job,
                                     const bool use_async) const {
  Async& a = *async_;
  if (use_async) {
    absl::MutexLock lock(a.mutex);
    if (a.callback) {
      for (const auto& [done, zenz_wins] : a.compared) {
        if (done == job) return zenz_wins;
      }
      // Until a result is in: as decided last for this word here, else the
      // user word.
      bool provisional = false;
      for (const auto& [done, zenz_wins] : a.decided) {
        if (done.SamePlace(job)) {
          provisional = zenz_wins;
          break;
        }
      }
      // zenz's sentence is final only when no decode is running or waiting
      // (otherwise it is the last one plus the new kana): asked again then.
      if (a.running || a.pending.has_value()) return provisional;
      if (std::find(a.compares.begin(), a.compares.end(), job) ==
          a.compares.end()) {
        // Only for the newest prompt: older ones are dropped.
        std::erase_if(a.compares, [&](const CompareJob& waiting) {
          return waiting.left != job.left || waiting.right != job.right ||
                 waiting.key != job.key;
        });
        a.compares.push_front(std::move(job));
        if (a.compares.size() > Async::kMaxCompares) a.compares.pop_back();
      }
      return provisional;
    }
  }
  return CompareNow(job);
}

bool ZenzSupplementalModel::ConvertKeystroke(
    const ConversionRequest& request, const std::string& key,
    const prediction::Result& base,
    const std::vector<std::string>& span_keys, absl::string_view left_context,
    absl::string_view preedit, bool use_async, Aligned& top, Aligned& gated,
    bool no_wait, bool peek, bool* refused) const {
  top = Aligned{.prob = 1.0};
  gated = Aligned{.prob = 1.0};
  async_->speculate = SpeculationRequested(request);
  const std::string& right = request.context().following_text();
  const std::vector<std::string> key_chars = SplitChars(key);
  // Where the learned bias's dictionary words apply (`key` is base's).
  const std::vector<MozcSegment> segments = MozcSegments(base);
  no_wait = no_wait && use_async;
  // Without waiting: one background decode of the whole reading (the pieces
  // before the last one would be decoded in the foreground), but around
  // what is shown as it is (the live editor's voice blocks).
  const std::vector<composer::SpokenSpan>& spoken =
      request.composer().spoken_spans();
  const std::vector<Piece> pieces =
      no_wait ? (spoken.empty()
                     ? std::vector<Piece>{{0, key_chars.size(), std::nullopt}}
                     : SplitBySpoken(key_chars, spoken))
              : CutLongPieces(key_chars, SplitBySpoken(key_chars, spoken));
  if (pieces.size() <= 1 && !HasSpoken(pieces)) {
    ZenzModel::GreedyResult g =
        use_async ? KeystrokeGreedy(left_context, right, key, segments,
                                    nullptr, no_wait, peek)
                  : CachedGreedy(left_context, right, key, segments);
    if (g.refused && refused != nullptr) *refused = true;
    if (!AppendTypedPiece(std::move(g), key, span_keys, preedit, top, gated)) {
      return false;
    }
    gated.prob = top.prob;
    KeepUserWords(base, left_context, right, key, use_async, top, gated);
    DropSuppressedWords(base, top, gated);
    return true;
  }
  // Pieces (spoken or fixed parts, long input): fixed parts are shown as
  // they are; each typed part is converted with everything before it as the
  // left context. Only the last part is decoded in the background (it is the
  // one being typed); the earlier ones are remembered.
  std::string left(left_context);
  PieceOf piece_of;  // for the last piece
  for (size_t i = 0; i < pieces.size(); ++i) {
    const Piece& piece = pieces[i];
    const std::string piece_key = JoinChars(key_chars, piece.begin, piece.end);
    if (i + 1 < pieces.size()) {
      // A cut before this piece: from it to the last piece.
      piece_of.earlier.emplace_back(left, "");
      for (auto& entry : piece_of.earlier) entry.second += piece_key;
    }
    if (piece.spoken.has_value()) {
      // As recognized, not written by the model (a completion is the
      // model's); nothing replaces it.
      top.spans.push_back({piece_key, *piece.spoken});
      if (!piece.by_model) MarkUnwritten(top.spans.back());
      top.spans.back().fixed = true;
      gated.spans.push_back(top.spans.back());
      top.value += *piece.spoken;
      gated.value += *piece.spoken;
      left += *piece.spoken;
      continue;
    }
    const bool last = i + 1 == pieces.size();
    const std::vector<MozcSegment> piece_segments =
        SegmentsIn(segments, piece.begin, piece.end);
    ZenzModel::GreedyResult g =
        last && use_async
            ? KeystrokeGreedy(left, right, piece_key, piece_segments,
                              HasSpoken(pieces) ? nullptr : &piece_of,
                              no_wait, peek)
            : CachedGreedy(left, right, piece_key, piece_segments,
                           /*only_cached=*/peek);
    if (g.refused && refused != nullptr) *refused = true;
    // Not decoded yet (without waiting).
    if (no_wait && g.value.empty() && !g.refused) return false;
    const size_t top_size = top.value.size();
    if (!AppendTypedPiece(
            std::move(g), piece_key,
            SpanKeysIn(key_chars, span_keys, piece.begin, piece.end), preedit,
            top, gated)) {
      if (!HasSpoken(pieces)) return false;
      // The spoken text must stay as recognized: this piece from Mozc.
      for (AlignedSpan& span : BasePiece(key_chars, base, piece)) {
        top.value += span.value;
        gated.value += span.value;
        gated.spans.push_back(span);
        top.spans.push_back(std::move(span));
      }
    }
    left += top.value.substr(top_size);
  }
  gated.prob = top.prob;
  KeepUserWords(base, left_context, right, key, use_async, top, gated);
  DropSuppressedWords(base, top, gated);
  return true;
}

void ZenzSupplementalModel::PostCorrectKeystroke(
    const ConversionRequest& request, const std::string& key,
    const std::vector<std::string>& span_keys, absl::string_view left_context,
    absl::string_view preedit, const prediction::Result& base,
    std::vector<prediction::Result>& results) const {
  Aligned top, gated;
  if (!ConvertKeystroke(request, key, base, span_keys, left_context, preedit,
                        /*use_async=*/true, top, gated)) {
    return;
  }
  std::vector<prediction::Result> zenz_results;
  if (request.request().enable_live_conversion() && gated.value != top.value) {
    zenz_results.push_back(MakeResult(base, key, WithForms(request.config(), gated)));
  }
  zenz_results.push_back(MakeResult(base, key, WithForms(request.config(), top)));
  std::erase_if(zenz_results, [](const prediction::Result& r) {
    return r.inner_segment_boundary.empty();
  });
  if (zenz_results.empty()) return;
  for (prediction::Result& r : results) {
    if (std::none_of(zenz_results.begin(), zenz_results.end(),
                     [&](const prediction::Result& z) {
                       return z.value == r.value && z.key == r.key;
                     })) {
      zenz_results.push_back(std::move(r));
    }
  }
  results = std::move(zenz_results);
}

const prediction::Result* ZenzSupplementalModel::SuggestionBase(
    const std::vector<prediction::Result>& results,
    const absl::string_view key,
    const prediction::Result* conversion) const {
  const prediction::Result* mozc = nullptr;
  bool first = true;
  for (const prediction::Result& r : results) {
    if (r.key.empty() || r.key != key) continue;
    if (first) {
      first = false;
      if (!UserWordSpans(r).empty()) return &r;
    }
    if (mozc == nullptr && (r.attributes & converter::Attribute::REALTIME_TOP)) {
      mozc = &r;
    }
  }
  if (conversion != nullptr && conversion->key == key) return conversion;
  return mozc;
}

bool ZenzSupplementalModel::Requested(const ConversionRequest& request) {
  return RewriterInterface::DisableLegacyRewriter(
      request, RewriterInterface::kDisableCollocation);
}

bool ZenzSupplementalModel::SpeculationRequested(
    const ConversionRequest& request) {
  return request.config().zen_config().npu_speculate_space();
}

// The exit of the form layer (docs/design_doc/form_layer.md §6): the widths
// of what the model wrote. Where the user chose a width for (reading,
// canonical text) it is that; anywhere else the settings' conversion rule of
// the group (the last form of a group: the form the live display showed
// before any choice). A form is never pushed into the decode.
ZenzSupplementalModel::Aligned ZenzSupplementalModel::WithForms(
    const config::Config& config, Aligned a) const {
  const std::shared_ptr<const LearnedBias> bias = learned_bias();
  const zen::form::FormRules rules = zen::form::FormRulesFromConfig(config);
  const zen::form::LastForms last = zen::form::LastFormsStore::Global().Get();
  bool changed = false;
  for (AlignedSpan& span : a.spans) {
    // Spoken text (and a completion) is shown as it is, in the widths it
    // was recognized in (voice_segments.md V6).
    if (span.fixed) continue;
    const std::vector<std::string> key_chars =
        Util::SplitStringToUtf8Chars(span.key);
    const zen::form::Folded folded = zen::form::Canonicalize(span.value);
    const std::string text = folded.text.str();
    std::vector<zen::form::ExplicitForm> chosen;
    if (bias != nullptr && bias->has_forms()) {
      for (size_t b = 0; b < key_chars.size(); ++b) {
        std::string reading;
        for (size_t e = b; e < key_chars.size(); ++e) {
          reading += key_chars[e];
          const auto* units = bias->FormsForReading(reading);
          if (units == nullptr) continue;
          std::string before, after;
          for (size_t k = 0; k < b; ++k) before += key_chars[k];
          for (size_t k = e + 1; k < key_chars.size(); ++k) {
            after += key_chars[k];
          }
          for (const auto& [unit, unit_forms] : *units) {
            if (text.find(unit) == std::string::npos) continue;
            // The unit is where the reading is: the value aligns with the
            // reading cut at it (before | reading | after).
            const std::optional<std::vector<AlignedSpan>> aligned =
                AlignToSpans(span.key, text, {before, reading, after});
            if (!aligned.has_value()) continue;
            size_t offset = 0;
            bool found = false;
            for (const AlignedSpan& piece : *aligned) {
              if (piece.key == reading && piece.value == unit) {
                found = true;
                break;
              }
              offset += Util::CharsLen(piece.value);
            }
            if (!found) continue;
            std::vector<zen::form::FormRecord::Run> runs;
            for (const auto& run : unit_forms.runs()) {
              runs.push_back({offset + run.begin, offset + run.end});
            }
            chosen.push_back({offset, offset + Util::CharsLen(unit),
                              zen::form::FormRecord::FromRuns(std::move(runs))});
          }
        }
      }
    }
    const zen::form::FormRecord forms = zen::form::ResolveForms(
        folded.text, zen::form::Stage::kConversion, rules, last, chosen);
    const std::string rendered = zen::form::Render(folded.text, forms);
    if (rendered == span.value) continue;
    // The per-character arrays follow the characters of the new value (a
    // half-width voiced kana is two of them for one canonical character).
    const zen::form::Folded again = zen::form::Canonicalize(rendered);
    auto remap = [&](auto values) {
      if (values.size() != folded.positions.ime_size()) return values;
      decltype(values) out;
      for (size_t j = 0; j < again.positions.ime_size(); ++j) {
        const size_t canonical = again.positions.ToCanonical(j).pos;
        out.push_back(values[folded.positions.ToIme(canonical)]);
      }
      return out;
    };
    span.unwritten = remap(span.unwritten);
    span.applied = remap(span.applied);
    span.value = rendered;
    changed = true;
  }
  if (!changed) return a;
  a.value.clear();
  for (const AlignedSpan& span : a.spans) a.value += span.value;
  return a;
}

std::optional<prediction::Result> ZenzSupplementalModel::LiveDisplay(
    const ConversionRequest& request, const prediction::Result& base,
    const bool start) const {
  if (!model() || base.key.empty() || !Requested(request)) return std::nullopt;
  std::vector<std::string> span_keys;
  for (const auto& seg : base.inner_segments()) {
    span_keys.emplace_back(seg.GetKey());
  }
  if (span_keys.empty()) span_keys.push_back(base.key);
  Aligned top, gated;
  bool refused = false;
  // The greedy decode, remembered, in the background only.
  if (!ConvertKeystroke(request, base.key, base, span_keys,
                        LeftContext(request), "",
                        /*use_async=*/true, top, gated, /*no_wait=*/true,
                        /*peek=*/!start, &refused)) {
    // Too long for zenz: Mozc's conversion (else it is not decoded yet).
    if (refused) return base;
    return std::nullopt;
  }
  // Not gated: the context is cut short at the cut, where the model is
  // seldom sure, and kana would also wipe out what was shown before.
  return MakeResult(base, base.key, WithForms(request.config(), top));
}

std::optional<std::vector<AlignedSpan>> ZenzSupplementalModel::Baseline(
    const ConversionRequest& request, absl::string_view left_context,
    absl::string_view reading) const {
  if (!model() || reading.empty()) return std::nullopt;
  prediction::Result base;
  base.key = std::string(reading);
  base.value = std::string(reading);
  const std::string key = std::string(reading);
  Aligned top, gated;
  if (!ConvertKeystroke(request, key, base, {key}, left_context, "",
                        /*use_async=*/false, top, gated)) {
    return std::nullopt;
  }
  return WithForms(request.config(), std::move(top)).spans;
}

std::optional<prediction::Result> ZenzSupplementalModel::LiveConvert(
    const ConversionRequest& request, const prediction::Result& base) const {
  if (!model() || base.key.empty() || !Requested(request)) return std::nullopt;
  std::vector<std::string> span_keys;
  for (const auto& seg : base.inner_segments()) {
    span_keys.emplace_back(seg.GetKey());
  }
  if (span_keys.empty()) span_keys.push_back(base.key);
  Aligned top, gated;
  // Now, stopping the background decode (one key press waits for this).
  if (!ConvertKeystroke(request, base.key, base, span_keys,
                        LeftContext(request), "",
                        /*use_async=*/true, top, gated)) {
    return std::nullopt;
  }
  return MakeResult(base, base.key, WithForms(request.config(), top));
}

void ZenzSupplementalModel::PostCorrect(
    const ConversionRequest& request,
    std::vector<prediction::Result>& results) const {
  PostCorrectPrediction(request, results, /*conversion=*/nullptr);
}

void ZenzSupplementalModel::PostCorrectPrediction(
    const ConversionRequest& request, std::vector<prediction::Result>& results,
    const prediction::Result* conversion) const {
  if (!model() || results.empty() || !Requested(request)) return;
  const bool is_conversion =
      request.request_type() == ConversionRequest::CONVERSION;
  if (!is_conversion && !options_.enable_for_prediction) {
    return;
  }

  // The result for the whole reading: the top one for conversion; for
  // suggestion, see SuggestionBase (others may be longer predictions).
  const prediction::Result* base = &results.front();
  if (!is_conversion) {
    base = SuggestionBase(results, request.key(), conversion);
    if (base == nullptr) return;
  }
  const prediction::Result base_copy = *base;
  const std::string key = base_copy.key;
  if (key.empty()) return;

  std::vector<std::string> span_keys;
  for (const auto& seg : base_copy.inner_segments()) {
    span_keys.emplace_back(seg.GetKey());
  }
  if (span_keys.empty()) span_keys.push_back(key);

  const absl::string_view left_context = LeftContext(request);
  const std::string preedit = request.composer().GetStringForPreedit();

  // Keystrokes (suggestion): one greedy decode with draft verification; the
  // live display gates spans by the product of their characters'
  // probabilities. Space (prediction) and conversion use beam search for a
  // list of alternatives.
  const bool is_keystroke =
      request.options().is_keystroke_suggestion ||
      request.request_type() == ConversionRequest::SUGGESTION ||
      request.request_type() == ConversionRequest::PARTIAL_SUGGESTION;
  if (is_keystroke) {
    PostCorrectKeystroke(request, key, span_keys, left_context, preedit,
                         base_copy, results);
    return;
  }

  // Long input cut into pieces (see CutLongPieces): the beam reconverts the
  // last typed piece only, after the earlier pieces as converted for the
  // display; otherwise the whole reading.
  const std::vector<std::string> key_chars = SplitChars(key);
  const std::vector<Piece> pieces = CutLongPieces(
      key_chars, SplitBySpoken(key_chars, request.composer().spoken_spans()));
  Aligned prefix{.prob = 1.0};
  std::string beam_key = key;
  std::vector<std::string> beam_span_keys = span_keys;
  std::vector<MozcSegment> beam_segments = MozcSegments(base_copy);
  if (pieces.size() > 1 && !pieces.back().spoken.has_value()) {
    Aligned top, gated;
    const size_t tail_begin = pieces.back().begin;
    const size_t prefix_bytes = JoinChars(key_chars, 0, tail_begin).size();
    if (ConvertKeystroke(request, key, base_copy, span_keys, left_context,
                         preedit, /*use_async=*/false, top, gated)) {
      size_t bytes = 0;
      for (const AlignedSpan& span : top.spans) {
        if (bytes >= prefix_bytes) break;
        prefix.spans.push_back(span);
        prefix.value += span.value;
        bytes += span.key.size();
      }
      if (bytes == prefix_bytes) {
        beam_key = JoinChars(key_chars, tail_begin, key_chars.size());
        beam_span_keys =
            SpanKeysIn(key_chars, span_keys, tail_begin, key_chars.size());
        beam_segments =
            SegmentsIn(beam_segments, tail_begin, key_chars.size());
      } else {
        prefix = Aligned{.prob = 1.0};  // pieces not aligned: the whole
      }
    }
  }
  std::string beam_left(left_context);
  beam_left += prefix.value;

  CancelBackground();  // the beam search needs the model now
  const std::vector<ZenzModel::Candidate> candidates = model()->Convert(
      beam_left, request.context().following_text(), beam_key,
      is_conversion ? options_.beam_width : options_.prediction_beam_width,
      beam_segments);

  std::vector<Aligned> beam;
  for (const ZenzModel::Candidate& c : candidates) {
    const std::string value = StripAddedPunctuation(beam_key, c.value);
    if (value.empty()) continue;
    std::optional<std::vector<AlignedSpan>> spans =
        AlignToSpans(beam_key, value, beam_span_keys);
    if (!spans.has_value() || spans->empty()) continue;
    // Written past the reading: the next candidate.
    if (!AgreesWithReading(*spans)) continue;
    Aligned a{.value = prefix.value,
              .prob = std::exp(c.log_prob),
              .spans = prefix.spans};
    // Punctuation as the preedit shows it (the query may have "?" where the
    // preedit shows "？"; zenz writes half-width).
    size_t at = 0;  // in characters of the candidate's value
    for (AlignedSpan& s : *spans) {
      // (The value's punctuation was stripped from its end only.)
      const size_t len = Util::CharsLen(s.value);
      for (size_t i = at; i < at + len && i < c.applied.size(); ++i) {
        if (c.applied[i] == nullptr) continue;
        s.learned = true;
        s.applied.resize(len);
        s.applied[i - at] = c.applied[i];
      }
      at += len;
      s.value = MatchSymbolForms(s.value, preedit);
      a.value += s.value;
      a.spans.push_back(std::move(s));
    }
    auto same = std::find_if(
        beam.begin(), beam.end(),
        [&](const Aligned& b) { return b.value == a.value; });
    if (same != beam.end()) {
      same->prob += a.prob;  // e.g. differing only in stripped punctuation
      continue;
    }
    beam.push_back(std::move(a));
  }
  // The user dictionary's suppression words are in none of them (the
  // display drops them the same way: DropSuppressedWords).
  std::erase_if(beam, [&](const Aligned& a) {
    return !SuppressedSpans(base_copy, a).empty();
  });
  if (beam.empty()) return;

  std::vector<prediction::Result> zenz_results;
  // Spoken parts and user dictionary words: the conversion that keeps them
  // leads; the beam reconverts them from the reading as alternatives. (What
  // the live display showed is put first by the engine itself:
  // EngineConverter::PredictForLiveConversion, LiveEditor::OnCandidates.)
  if (HasSpoken(pieces) || !UserWordSpans(base_copy).empty()) {
    Aligned top, gated;
    if (ConvertKeystroke(request, key, base_copy, span_keys, left_context,
                         preedit, /*use_async=*/false, top, gated)) {
      prediction::Result r = MakeResult(base_copy, key, WithForms(request.config(), top));
      if (!r.inner_segment_boundary.empty()) {
        zenz_results.push_back(std::move(r));
      }
    }
  }
  // The live display only matters when live conversion shows it; otherwise
  // the plain top conversion leads (e.g. what right Shift peeks at).
  if (!is_conversion && request.request().enable_live_conversion()) {
    const Aligned gated =
        GateBySpan(key, beam, options_.span_confidence_threshold, preedit);
    if (gated.value != beam.front().value) {
      zenz_results.push_back(MakeResult(base_copy, key, WithForms(request.config(), gated)));
    }
  }
  for (const Aligned& a : beam) {
    prediction::Result r = MakeResult(base_copy, key, WithForms(request.config(), a));
    if (r.inner_segment_boundary.empty() ||
        std::any_of(zenz_results.begin(), zenz_results.end(),
                    [&](const prediction::Result& z) {
                      return z.value == r.value;
                    })) {
      continue;
    }
    zenz_results.push_back(std::move(r));
  }
  if (zenz_results.empty()) return;

  // zenz results first, then Mozc's results not already included.
  for (prediction::Result& r : results) {
    if (std::none_of(zenz_results.begin(), zenz_results.end(),
                     [&](const prediction::Result& z) {
                       return z.value == r.value && z.key == r.key;
                     })) {
      zenz_results.push_back(std::move(r));
    }
  }
  results = std::move(zenz_results);
}

}  // namespace mozc::zenz
