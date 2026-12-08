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

#include "zen/zenz_switcher.h"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "engine/commit_record.h"
#include "request/conversion_request.h"
#include "zen/learning/zen_learning.h"

namespace mozc {
namespace zen {

ZenzSwitcher::ZenzSwitcher(Build build, ReleaseNpu release_npu)
    : release_npu_(std::move(release_npu)),
      reloader_(
          [this, build = std::move(build)](const ZenzEngineSettings& settings) {
            // The NPU handed over: the model in use closes its context
            // before the new one opens one.
            if (settings.npu && !settings.gpu) {
              if (const std::shared_ptr<Model> current = Current()) {
                ReleaseNpuOf(*current);
              }
            }
            return build(settings);
          },
          [this](std::shared_ptr<Model> model) { Install(std::move(model)); }) {}

ZenzSwitcher::~ZenzSwitcher() = default;

void ZenzSwitcher::Want(std::optional<ZenzEngineSettings> settings) {
  reloader_.Want(std::move(settings));
}

void ZenzSwitcher::Install(std::shared_ptr<Model> model) {
  std::shared_ptr<Model> old;
  const bool on = model != nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // Ready before any call reaches it: the user's words, and the worker
    // (its warm-up first) when a frontend is called back.
    if (model != nullptr) {
      model->SetDictionaries(user_dictionary_, dictionary_);
      // (Nothing decodes yet: this does not wait.)
      model->SetLearnedBias(learned_bias_);
      if (callback_) model->SetUpdateCallback(callback_);
    }
    old = std::move(current_);
    current_ = std::move(model);
  }
  if (old != nullptr) {
    // Out of use: its background work (results no one would see) stops
    // now; a call already made on it (a keystroke's conversion, Space)
    // finishes with its answer, and the model is destroyed after it
    // (Retire). (Outside the lock: a completion dropped is answered.)
    old->StopBackground();
    // Closed (no engine wanted): the NPU is let go of now (after the call
    // on it, if any), not when the model is destroyed, so that a model
    // built soon after (switched on again) can open it.
    if (!on) ReleaseNpuOf(*old);
  }
  LOG(INFO) << "zenz: " << (on ? "new model in use" : "no model");
  ++installs_;
  reloader_.Retire(std::move(old));
}

void ZenzSwitcher::ReleaseNpuOf(Model& model) const {
  if (release_npu_) {
    release_npu_(model);
  } else {
    model.ReleaseNpu();
  }
}

std::shared_ptr<ZenzSwitcher::Model> ZenzSwitcher::Current() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return current_;
}

void ZenzSwitcher::SetDictionaries(
    const dictionary::UserDictionaryInterface* user,
    const dictionary::DictionaryInterface* dictionary) {
  std::lock_guard<std::mutex> lock(mutex_);
  user_dictionary_ = user;
  dictionary_ = dictionary;
  if (current_ != nullptr) current_->SetDictionaries(user, dictionary);
}

void ZenzSwitcher::SetUpdateCallback(std::function<void()> callback) {
  std::lock_guard<std::mutex> lock(mutex_);
  callback_ = std::move(callback);
  if (current_ != nullptr) current_->SetUpdateCallback(callback_);
}

void ZenzSwitcher::SetLearnedBias(
    std::shared_ptr<const zenz::LearnedBias> bias) {
  std::shared_ptr<Model> model;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    learned_bias_ = bias;
    model = current_;
  }
  // Not under the lock: the model may wait for a decode under way. A model
  // put in use meanwhile got the bias from Install.
  if (model == nullptr) return;
  model->SetLearnedBias(std::move(bias));
  model->ClearCache();
}

void ZenzSwitcher::RequestCompletion(
    std::string left_context, std::string reading, std::string display,
    std::function<void(Model::Completion)> done,
    std::optional<double> threshold) {
  if (const std::shared_ptr<Model> model = Current()) {
    model->RequestCompletion(std::move(left_context), std::move(reading),
                             std::move(display), std::move(done), threshold);
  }
}

bool ZenzSwitcher::IsAvailable() const {
  const std::shared_ptr<Model> model = Current();
  return model != nullptr && model->IsAvailable();
}

void ZenzSwitcher::PostCorrect(const ConversionRequest& request,
                               std::vector<prediction::Result>& results) const {
  if (const std::shared_ptr<Model> model = Current()) {
    model->PostCorrect(request, results);
  }
}

void ZenzSwitcher::PostCorrectPrediction(
    const ConversionRequest& request, std::vector<prediction::Result>& results,
    const prediction::Result* conversion) const {
  if (const std::shared_ptr<Model> model = Current()) {
    model->PostCorrectPrediction(request, results, conversion);
  }
}

std::optional<prediction::Result> ZenzSwitcher::LiveDisplay(
    const ConversionRequest& request, const prediction::Result& base,
    bool start) const {
  const std::shared_ptr<Model> model = Current();
  if (model == nullptr) return std::nullopt;
  return model->LiveDisplay(request, base, start);
}

std::optional<prediction::Result> ZenzSwitcher::LiveConvert(
    const ConversionRequest& request, const prediction::Result& base) const {
  const std::shared_ptr<Model> model = Current();
  if (model == nullptr) return std::nullopt;
  return model->LiveConvert(request, base);
}

void ZenzSwitcher::SetLearning(std::unique_ptr<ZenLearning> learning) {
  learning_ = std::move(learning);
}

void ZenzSwitcher::ClearUserHistory() {
  if (keep_learning_on_clear_.load()) return;
  if (learning_ != nullptr) learning_->Clear();
}

void ZenzSwitcher::SetKeepLearningOnClear(bool keep) {
  keep_learning_on_clear_.store(keep);
}

void ZenzSwitcher::ClearHistoryEntry(absl::string_view key,
                                     absl::string_view value) {
  if (learning_ != nullptr) learning_->DeleteSurface(key, value);
}

void ZenzSwitcher::UserDictionaryReloading() {
  if (learning_ != nullptr) learning_->CheckUserDictionary();
}

std::optional<ZenLearning::GapResult> ZenzSwitcher::MeasureGap(
    const ZenLearning::GapQuery& query) const {
  const std::shared_ptr<Model> model = Current();
  if (model == nullptr) return std::nullopt;
  const std::optional<Model::GapMeasure> measure = model->MeasureGap(
      query.left_context, query.reading, query.original, query.corrected);
  if (!measure.has_value()) return std::nullopt;
  return ZenLearning::GapResult{measure->gap, measure->model};
}

void ZenzSwitcher::Learn(const ConversionRequest& request,
                         const engine::CommitRecord& record) const {
  if (learning_ != nullptr) learning_->RecordCommit(request, record);
}

void ZenzSwitcher::LearnPrediction(const ConversionRequest& request,
                                   absl::string_view reading,
                                   absl::string_view surface) const {
  if (learning_ != nullptr) {
    learning_->RecordPrediction(request, std::string(reading),
                                std::string(surface));
  }
}

std::optional<std::vector<engine::CommitRecord::Shown>> ZenzSwitcher::Baseline(
    const ConversionRequest& request, absl::string_view left_context,
    absl::string_view reading) const {
  const std::shared_ptr<Model> model = Current();
  if (model == nullptr) return std::nullopt;
  const std::optional<std::vector<zenz::AlignedSpan>> spans =
      model->Baseline(request, left_context, reading);
  if (!spans.has_value() || spans->empty()) return std::nullopt;
  std::vector<engine::CommitRecord::Shown> pieces;
  for (const zenz::AlignedSpan& span : *spans) {
    engine::CommitRecord::Shown shown;
    shown.reading = span.key;
    shown.surface = span.value;
    const size_t length = Util::CharsLen(span.value);
    for (size_t i = 0; i < length; ++i) {
      shown.writer.push_back(i < span.unwritten.size() && span.unwritten[i]
                                 ? live::Writer::kOther
                                 : live::Writer::kModel);
    }
    shown.applied = span.applied;
    pieces.push_back(std::move(shown));
  }
  return pieces;
}

bool ZenzSwitcher::IsBackgroundBusy() const {
  const std::shared_ptr<Model> model = Current();
  return model != nullptr && model->IsBackgroundBusy();
}

}  // namespace zen
}  // namespace mozc
