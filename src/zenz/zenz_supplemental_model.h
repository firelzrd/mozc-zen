// Copyright 2010-2021, Google Inc.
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
//     * Neither the name of Google Inc. nor the names of its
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

#ifndef MOZC_ZENZ_ZENZ_SUPPLEMENTAL_MODEL_H_
#define MOZC_ZENZ_ZENZ_SUPPLEMENTAL_MODEL_H_

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "composer/composer.h"
#include "dictionary/dictionary_interface.h"
#include "engine/supplemental_model_interface.h"
#include "prediction/result.h"
#include "request/conversion_request.h"
#include "zenz/reading_alignment.h"
#include "zenz/zenz_model.h"

namespace mozc::zenz {

// Supplemental model backed by zenz. PostCorrect() puts zenz conversions,
// aligned to Mozc's bunsetsu segmentation, in front of Mozc's results; the
// converter then resizes segments and promotes them
// (Converter::MaybeApplyPredictionToConversion).
//
// For SUGGESTION / PREDICTION zenz conversions lead the results; with
// Request.enable_live_conversion the first one is the live display: the top
// conversion with the spans the beam does not agree on left in kana,
// followed by the top conversion itself.
//
// PostCorrect is only called by the converter when the request has
// RewriterInterface::kDisableCollocation in
// decoder_experiment_params.disable_legacy_rewriter_in_all_conversion_mode.
class ZenzSupplementalModel : public engine::SupplementalModelInterface {
 public:
  // A conversion with its spans aligned to the reading.
  struct Aligned {
    std::string value;
    double prob = 0;
    std::vector<AlignedSpan> spans;
  };

  struct Options {
    int beam_width = 5;
    // Also run for SUGGESTION / PREDICTION (every keystroke). A beam search
    // costs tens of milliseconds on CPU.
    bool enable_for_prediction = true;
    int prediction_beam_width = 4;
    // Live conversion keeps a span in kana unless this share of the beam
    // probability agrees with the top candidate on it.
    double span_confidence_threshold = 0.5;
    // Next-phrase completions are offered from this probability (of the
    // whole predicted reading) up. On sample contexts the ones above 0.05
    // were right (おります。, いたします。, ございます。) and the ones below
    // 0.005 mostly not.
    double completion_threshold = 0.05;
    int completion_max_chars = 16;
  };

  // A predicted continuation: its reading and its conversion.
  struct Completion {
    std::string reading;
    std::string value;
    double prob = 0;
  };

  ZenzSupplementalModel(std::unique_ptr<ZenzModel> model,
                        const Options& options);

  // Returns nullptr if the model cannot be loaded (or llama.cpp is absent).
  static std::unique_ptr<ZenzSupplementalModel> CreateFromFile(
      const std::string& gguf_path, const ZenzModel::Options& model_options,
      const Options& options);

  ~ZenzSupplementalModel() override;

  bool IsAvailable() const override { return model_ != nullptr; }

  // Makes keystroke decoding asynchronous: a keystroke that appends to the
  // reading returns at once with the last result plus the new kana, decoding
  // runs on a worker thread (an outdated run is cancelled), and `callback`
  // is called on that thread when a newer result is ready; the frontend then
  // asks again (REFRESH_SUGGESTION) and gets it from the cache. Other edits,
  // prediction and conversion stay synchronous. nullptr disables it.
  // Words of this user dictionary that Mozc's own conversion uses are kept
  // as they are; zenz converts the rest around them (as with spoken text).
  // The dictionary must outlive this model (both belong to the modules).
  void SetUserDictionary(
      const dictionary::UserDictionaryInterface* dictionary) {
    user_dictionary_ = dictionary;
  }

  void SetUpdateCallback(std::function<void()> callback);

  // Predicts how the input goes on after `reading` (hiragana, may be empty)
  // with `left_context` before it, converted after `left_context` +
  // `display` (what the reading is shown as), in the background after any
  // keystroke decode; `done` gets it on the worker thread, or nothing (empty
  // reading) when unsure. A newer request replaces one not yet started.
  void RequestCompletion(std::string left_context, std::string reading,
                         std::string display,
                         std::function<void(Completion)> done);

  void PostCorrect(const ConversionRequest& request,
                   std::vector<prediction::Result>& results) const override;
  std::optional<prediction::Result> LiveDisplay(
      const ConversionRequest& request, const prediction::Result& base,
      bool start) const override;
  std::optional<prediction::Result> LiveConvert(
      const ConversionRequest& request,
      const prediction::Result& base) const override;
  bool IsBackgroundBusy() const override;

 private:
  struct Async;

  // Greedy result for the keystroke, from the cache or computed; with the
  // asynchronous mode it may be an interim one.
  // The last piece of a reading cut into pieces: for each earlier cut, the
  // left context of the piece after it and the reading from there to the
  // last piece (what may have been decoded as one before the newer cut).
  struct PieceOf {
    std::vector<std::pair<std::string, std::string>> earlier;
  };
  // With `no_wait`, a reading without a ready result is decoded in the
  // background only, and the result is empty.
  ZenzModel::GreedyResult KeystrokeGreedy(
      absl::string_view left_context, absl::string_view right_context,
      const std::string& key, const PieceOf* piece_of = nullptr,
      bool no_wait = false, bool peek = false) const;
  // Synchronous decode, remembered for readings that come before a spoken
  // part.
  ZenzModel::GreedyResult CachedGreedy(absl::string_view left_context,
                                       absl::string_view right_context,
                                       const std::string& key) const;
  // A conversion of the whole reading for the keystroke path, with spoken
  // parts kept as recognized; `top` is ungated, `gated` the live display.
  // Parts of the reading shown as they are: spoken text, and user
  // dictionary words in Mozc's conversion `base`.
  std::vector<composer::SpokenSpan> FixedSpans(
      const ConversionRequest& request, const prediction::Result& base) const;
  bool ConvertKeystroke(const ConversionRequest& request,
                        const std::string& key,
                        const prediction::Result& base,
                        const std::vector<std::string>& span_keys,
                        absl::string_view left_context,
                        absl::string_view preedit, bool use_async,
                        Aligned& top, Aligned& gated, bool no_wait = false,
                        bool peek = false) const;
  bool AppendTypedPiece(ZenzModel::GreedyResult g, const std::string& key,
                        const std::vector<std::string>& span_keys,
                        absl::string_view preedit, Aligned& top,
                        Aligned& gated) const;
  void CancelBackground() const;
  struct CompletionJob {
    std::string left, reading, display;
    std::function<void(Completion)> done;
  };
  void WorkerLoop();
  void RunCompletion(CompletionJob job) const;

  void PostCorrectKeystroke(const ConversionRequest& request,
                            const std::string& key,
                            const std::vector<std::string>& span_keys,
                            absl::string_view left_context,
                            absl::string_view preedit,
                            const prediction::Result& base,
                            std::vector<prediction::Result>& results) const;

  std::unique_ptr<ZenzModel> model_;
  Options options_;
  const std::unique_ptr<Async> async_;
  const dictionary::UserDictionaryInterface* user_dictionary_ = nullptr;
};

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_ZENZ_SUPPLEMENTAL_MODEL_H_
