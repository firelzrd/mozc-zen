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

#ifndef MOZC_ZEN_ZENZ_SWITCHER_H_
#define MOZC_ZEN_ZENZ_SWITCHER_H_

// The engine's supplemental model: the zenz model built for the settings
// wanted last (Want()), switched to a new one when they change. A model is
// built and loaded in the background (EngineReloader); the one in use keeps
// serving until the new one is ready, then calls go to the new one. With no
// model (off, or none ready yet) it is unavailable: Mozc's own results.
// A model put out of use (replaced, or closed) answers the calls already
// made on it and is destroyed after them; its background work (warm-up,
// keystroke decodes queued, Space computed ahead, completions) is cancelled
// at once (ZenzSupplementalModel::StopBackground).
//
// Threads: the calls of the engine and of the frontend (any thread) take
// the model in use under the lock and call it without the lock, holding it
// for the call; the reloader's thread installs a new model under the lock
// and destroys the old one once no call holds it.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "dictionary/dictionary_interface.h"
#include "engine/commit_record.h"
#include "engine/supplemental_model_interface.h"
#include "prediction/result.h"
#include "request/conversion_request.h"
#include "zen/engine_reloader.h"
#include "zen/engine_settings.h"
#include "zen/learning/zen_learning.h"
#include "zenz/learned_bias.h"
#include "zenz/zenz_supplemental_model.h"

namespace mozc {
namespace zen {

class ZenzSwitcher : public engine::SupplementalModelInterface {
 public:
  using Model = zenz::ZenzSupplementalModel;
  // Builds the model for the settings, loaded (on the reloader's thread).
  using Build =
      std::function<std::unique_ptr<Model>(const ZenzEngineSettings&)>;
  // Makes a model close its NPU context (Model::ReleaseNpu; a seam for
  // tests).
  using ReleaseNpu = std::function<void(Model&)>;

  // Before a model that will want the NPU is built (npu on, GPU off), the
  // one in use releases it first (NPU hardware contexts are few; two
  // engines must not need one each): it goes on on the CPU until the new
  // one is put in use. A model closed (no model wanted any more) releases
  // it at once, too.
  explicit ZenzSwitcher(Build build, ReleaseNpu release_npu = nullptr);
  ~ZenzSwitcher() override;

  // The settings wanted (nullopt: no model); returns at once.
  void Want(std::optional<ZenzEngineSettings> settings);

  // As ZenzSupplementalModel's, kept for the models to come.
  void SetDictionaries(const dictionary::UserDictionaryInterface* user,
                       const dictionary::DictionaryInterface* dictionary);
  void SetUpdateCallback(std::function<void()> callback);
  // The learned bias (zenz_learning.md §7) the model in use decodes with
  // from now on, and every model put in use after it; null: none. The
  // model in use forgets what it decoded without it (ClearCache).
  void SetLearnedBias(std::shared_ptr<const zenz::LearnedBias> bias);
  // The engine's learning (zenz_learning.md), which hands its tables to
  // SetLearnedBias; set once, before the engine is used. The engine's
  // hooks below go to it.
  void SetLearning(std::unique_ptr<ZenLearning> learning);
  ZenLearning* learning() const { return learning_.get(); }
  // The gap of a correction (ZenLearning::Options::measure_gap), measured
  // with the model in use (none: nullopt). Runs a decode: not for the
  // thread of a keystroke.
  std::optional<ZenLearning::GapResult> MeasureGap(
      const ZenLearning::GapQuery& query) const;
  // To the model in use (none: no answer).
  void RequestCompletion(std::string left_context, std::string reading,
                         std::string display,
                         std::function<void(Model::Completion)> done,
                         std::optional<double> threshold = std::nullopt);

  bool IsAvailable() const override;
  void PostCorrect(const ConversionRequest& request,
                   std::vector<prediction::Result>& results) const override;
  void PostCorrectPrediction(
      const ConversionRequest& request,
      std::vector<prediction::Result>& results,
      const prediction::Result* conversion) const override;
  std::optional<prediction::Result> LiveDisplay(
      const ConversionRequest& request, const prediction::Result& base,
      bool start) const override;
  std::optional<prediction::Result> LiveConvert(
      const ConversionRequest& request,
      const prediction::Result& base) const override;
  bool IsBackgroundBusy() const override;
  // The learning's (none: nothing).
  void ClearUserHistory() override;
  // While set, ClearUserHistory() leaves zenz's own learning (the
  // corrections of the user) alone: clearing Mozc's history only.
  void SetKeepLearningOnClear(bool keep);
  void ClearHistoryEntry(absl::string_view key,
                         absl::string_view value) override;
  void UserDictionaryReloading() override;
  void Learn(const ConversionRequest& request,
             const engine::CommitRecord& record) const override;
  void LearnPrediction(const ConversionRequest& request,
                       absl::string_view reading,
                       absl::string_view surface) const override;
  // The baseline of Tab learning (ZenLearning::Options::baseline), with the
  // model in use.
  std::optional<std::vector<engine::CommitRecord::Shown>> Baseline(
      const ConversionRequest& request, absl::string_view left_context,
      absl::string_view reading) const;

  // How many times a model (or none) was put in use; for tools and tests.
  uint64_t installs() const { return installs_.load(); }

 private:
  std::shared_ptr<Model> Current() const;
  void Install(std::shared_ptr<Model> model);
  void ReleaseNpuOf(Model& model) const;

  mutable std::mutex mutex_;
  // Guarded by mutex_.
  std::shared_ptr<Model> current_;
  std::function<void()> callback_;
  const dictionary::UserDictionaryInterface* user_dictionary_ = nullptr;
  const dictionary::DictionaryInterface* dictionary_ = nullptr;
  std::shared_ptr<const zenz::LearnedBias> learned_bias_;
  std::atomic<uint64_t> installs_ = 0;
  std::atomic<bool> keep_learning_on_clear_ = false;
  const ReleaseNpu release_npu_;
  EngineReloader<ZenzEngineSettings, Model> reloader_;
  // Last: its thread, which sets the learned bias, stops first.
  std::unique_ptr<ZenLearning> learning_;
};

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ZENZ_SWITCHER_H_
