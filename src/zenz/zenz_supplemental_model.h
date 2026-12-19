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

#ifndef MOZC_ZENZ_ZENZ_SUPPLEMENTAL_MODEL_H_
#define MOZC_ZENZ_ZENZ_SUPPLEMENTAL_MODEL_H_

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "composer/composer.h"
#include "dictionary/dictionary_interface.h"
#include "engine/supplemental_model_interface.h"
#include "prediction/result.h"
#include "request/conversion_request.h"
#include "zenz/learned_bias.h"
#include "zenz/reading_alignment.h"
#include "zenz/zenz_model.h"

namespace mozc::zenz {

// Supplemental model backed by zenz. PostCorrect() puts zenz conversions,
// aligned to Mozc's bunsetsu segmentation, in front of Mozc's results; the
// converter then resizes segments and promotes them
// (Converter::MaybeApplyPredictionToConversion).
//
// For SUGGESTION / PREDICTION zenz conversions lead the results; with
// Request.enable_live_conversion the first one is the live display: the
// greedy conversion with the spans the model is not sure of left in kana,
// followed by the greedy conversion itself. No beam search: Space lists the
// greedy conversion and Mozc's (docs/design_doc/candidate_lists.md).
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

  // The model's first candidate for the whole `reading` after
  // `left_context`, as the pieces it is made of (the baseline of Tab
  // learning, prediction_history.md §2.9), with the learning in use and the
  // settings' widths; nullopt: no model, or it could not. Waits for the
  // model: for a background thread.
  std::optional<std::vector<AlignedSpan>> Baseline(
      const ConversionRequest& request, absl::string_view left_context,
      absl::string_view reading) const;

  // `a` with the widths the user chose put on it (form_layer.md §6).
  Aligned WithForms(const config::Config& config, Aligned a) const;

  struct Options {
    // Also run for SUGGESTION / PREDICTION (every keystroke).
    bool enable_for_prediction = true;
    // Live conversion keeps a span in kana unless the product of its
    // characters' probabilities reaches this.
    double span_confidence_threshold = 0.5;
    // A user dictionary word in Mozc's conversion gives way to the model's
    // conversion of its reading only when that is another dictionary word
    // of the reading (箸 for a registered 橋) and the context makes it more
    // probable than the user word by this log probability: the model's
    // sentence over the one with the user word, less the two words on their
    // own (so the model's general preference, e.g. 記者 over a registered
    // 汽車 typed alone, never overrides a user word); otherwise the user
    // word is shown.
    double user_word_override_margin = 1.0;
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
  // Returns at once and loads the model on a thread of its own (llama.cpp,
  // the GPU, the NPU and its weights take seconds), so an input method
  // starts without waiting. Until the model is ready the model is not
  // available (IsAvailable(): Mozc's results, no completion, nothing
  // computed ahead); then the background worker starts as usual (its
  // warm-up first) if it is wanted (SetUpdateCallback, RequestCompletion).
  // If the model cannot be loaded it stays unavailable.
  using ModelLoader =
      std::function<absl::StatusOr<std::unique_ptr<ZenzModel>>()>;
  static std::unique_ptr<ZenzSupplementalModel> CreateLoading(
      ModelLoader loader, const Options& options);
  static std::unique_ptr<ZenzSupplementalModel> CreateFromFileLoading(
      const std::string& gguf_path, const ZenzModel::Options& model_options,
      const Options& options);

  ~ZenzSupplementalModel() override;

  // The model is put out of use (replaced, or closed): its background work,
  // whose results would be thrown away (the warm-up, keystroke decodes not
  // yet done, comparisons, Space computed ahead, a completion: its `done`
  // gets no completion), is cancelled at once and none starts any more; no
  // more callbacks. The calls made on it (a keystroke's conversion, Space's)
  // still finish with their results; the destructor then joins
  // the worker.
  void StopBackground();

  // How much more probable the model finds `a` than `b` as the output for
  // `reading` after `left_context`: log P(a) - log P(b), the model's own
  // (no bonus, ZenzModel::ScoreTails), with the identity of its file
  // (ZenzModel::identity); nullopt where the model is not loaded or cannot
  // score them. Runs a decode: not for the thread of a keystroke.
  struct GapMeasure {
    double gap = 0.0;
    uint64_t model = 0;
  };
  std::optional<GapMeasure> MeasureGap(absl::string_view left_context,
                                       absl::string_view reading,
                                       absl::string_view a,
                                       absl::string_view b) const;

  bool IsAvailable() const override { return model() != nullptr; }
  // The model's NPU (ZenzModel::UsesNpu, ReleaseNpu); false before it is
  // loaded.
  bool UsesNpu() const { return model() != nullptr && model()->UsesNpu(); }
  bool ReleaseNpu() { return model() != nullptr && model()->ReleaseNpu(); }
  // Whether this request's session uses zenz: the user's switch, which
  // ApplyZenRequest (zen_engine.cc) turns into kDisableCollocation (and
  // which the model's lifetime follows: zen/engine_use.h); a session not
  // using it sends it nothing.
  static bool Requested(const ConversionRequest& request);

  // Makes keystroke decoding asynchronous: a keystroke that appends to the
  // reading returns at once with the last result plus the new kana, decoding
  // runs on a worker thread (an outdated run is cancelled), and `callback`
  // is called on that thread when a newer result is ready; the frontend then
  // asks again (REFRESH_SUGGESTION) and gets it from the cache. Other edits,
  // prediction and conversion stay synchronous. nullptr disables it.
  // Words of the user dictionary that Mozc's own conversion uses are shown
  // where zenz converts their reading otherwise, unless zenz is sure of
  // another word of `dictionary` (Mozc's whole dictionary) for it (see
  // Options::user_word_override_margin). The dictionaries must outlive
  // this model (all belong to the modules).
  void SetDictionaries(const dictionary::UserDictionaryInterface* user,
                       const dictionary::DictionaryInterface* dictionary) {
    user_dictionary_ = user;
    dictionary_ = dictionary;
  }

  void SetUpdateCallback(std::function<void()> callback);

  // Predicts how the input goes on after `reading` (hiragana, may be empty)
  // with `left_context` before it, converted after `left_context` +
  // `display` (what the reading is shown as), in the background after any
  // keystroke decode; `done` gets it on the worker thread, or nothing (empty
  // reading) when unsure. A newer request replaces one not yet started.
  // `threshold`: the user's (offered from this probability), as it is now;
  // nullopt: Options::completion_threshold.
  void RequestCompletion(std::string left_context, std::string reading,
                         std::string display,
                         std::function<void(Completion)> done,
                         std::optional<double> threshold = std::nullopt);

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
  // Forgets the results decoded so far (the latest keystroke results, the
  // remembered pieces, the input whose Space conversion is computed ahead):
  // for when the model decodes otherwise from now on (a new learned bias,
  // ZenzModel::SetLearnedBias). A decode under way when it is called is
  // decoded again.
  void ClearCache() override;
  // The model decodes with `bias` (learned_bias.h; ZenzModel::
  // SetLearnedBias) from now on, also once it is loaded (CreateLoading).
  // What was decoded before is still remembered: ClearCache.
  void SetLearnedBias(std::shared_ptr<const LearnedBias> bias);
  std::shared_ptr<const LearnedBias> learned_bias() const;
  // The segments of Mozc's conversion `base` (where it starts in characters
  // of base.key, and its content key): where the learned bias's user
  // dictionary words apply (MozcSegment). Every decode that has a base
  // passes them (LiveDisplay, LiveConvert, PostCorrect, the keystroke
  // decodes in the background and Space computed ahead); one without
  // (completions) passes none, so dictionary words do not apply there.
  static std::vector<MozcSegment> MozcSegments(const prediction::Result& base);
  // User dictionary words that are the content of one of the segments of
  // Mozc's conversion `base`, as spans of the reading (where KeepUserWords
  // puts them back); not those of low priority (zenz_learning.md §7.5).
  std::vector<composer::SpokenSpan> UserWordSpans(
      const prediction::Result& base) const;
  // The result for the whole reading `key` of a prediction (suggestion)
  // whose segments are the spans the model's conversion is aligned to (its
  // blocks in the live display), chosen by what it is: Mozc's first result
  // for the key if it has user dictionary words (a registered word for the
  // whole reading is a single-segment prediction); else Mozc's conversion of
  // the key (the converter's segments, as Mozc alone shows them and as the
  // live editor's LiveSpans has them): `conversion`, else the REALTIME_TOP
  // one of `results`. Never a result only for having several segments: the
  // realtime decoder's others may cut an unknown word into characters
  // (ニューラルネット|わ|ー|く), and the blocks would be those. Null: none
  // (no conversion of the key was made: nothing is post-corrected).
  const prediction::Result* SuggestionBase(
      const std::vector<prediction::Result>& results, absl::string_view key,
      const prediction::Result* conversion = nullptr) const;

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
  // background only, and the result is empty. With `wait` (Space), the
  // result of the reading itself, never an interim one: a decode of it in the
  // background (running or next) is waited for, what runs before it (an
  // outdated decode, a completion) stopped; else everything is stopped and
  // it is decoded now. With `typing` (a keystroke), never decoded now: a
  // reading without a result to show (not even an interim one) is decoded in
  // the background only, and the result is empty (Mozc's is shown), so that
  // a key never waits for the model's other work.
  // `segments`: Mozc's conversion of `key` (MozcSegments), part of what a
  // result is remembered for.
  ZenzModel::GreedyResult KeystrokeGreedy(
      absl::string_view left_context, absl::string_view right_context,
      const std::string& key, const std::vector<MozcSegment>& segments,
      const PieceOf* piece_of = nullptr, bool no_wait = false,
      bool peek = false, bool wait = false, bool typing = false) const;
  // Synchronous decode, remembered for readings that come before a spoken
  // part (`only_cached`: none, only what is remembered; else empty).
  // With `queue` (and `only_cached`): not decoded yet, it is decoded in
  // the background (as KeystrokeGreedy's `no_wait`), the result empty.
  ZenzModel::GreedyResult CachedGreedy(
      absl::string_view left_context, absl::string_view right_context,
      const std::string& key, const std::vector<MozcSegment>& segments,
      bool only_cached = false, bool queue = false) const;
  // A conversion of the whole reading for the keystroke path, with spoken
  // parts kept as recognized; `top` is ungated, `gated` the live display.
  // Puts the user words of `base` back into `top` and `gated` where zenz
  // converted their segment otherwise (see SetDictionaries). Where zenz
  // has another word of the reading, the two sentences are compared
  // (ZenzModel::ScoreTails): at once unless `use_async`; with `use_async`
  // in the background (the user word is shown until the result is in,
  // then the frontend is called back). The prompt is `left_context`,
  // `right_context` and `key`.
  void KeepUserWords(const prediction::Result& base,
                     absl::string_view left_context,
                     absl::string_view right_context, const std::string& key,
                     bool use_async, Aligned& top, Aligned& gated) const;
  struct CompareJob {
    // The prompt and the sentences: zenz's and the one with the user word.
    std::string left, right, key, zenz, user;
    // The word's reading and the two words, compared on their own too: what
    // the context adds is the difference.
    std::string word_key, zenz_word, user_word;
    // Where the word's reading starts in `key` (in characters).
    size_t start = 0;
    bool operator==(const CompareJob&) const = default;
    // The same two words (for their scores on their own).
    bool SameWords(const CompareJob& other) const {
      return word_key == other.word_key && zenz_word == other.zenz_word &&
             user_word == other.user_word;
    }
    // The same two words at the same place after the same left context
    // (the sentences may differ after it).
    bool SamePlace(const CompareJob& other) const {
      return SameWords(other) && left == other.left && start == other.start;
    }
  };
  // The spans of `conversion` with a suppression word of the user dictionary
  // (抑制単語), which Mozc's candidates never have, each with Mozc's
  // conversion of its segments in `base`: the one rule for every conversion
  // zenz makes.
  std::vector<std::pair<size_t, std::string>> SuppressedSpans(
      const prediction::Result& base, const Aligned& conversion) const;
  // Puts Mozc's conversion back into `top` and `gated` where zenz's has a
  // suppression word (SuppressedSpans).
  void DropSuppressedWords(const prediction::Result& base, Aligned& top,
                           Aligned& gated) const;
  // Whether zenz's sentence wins (computed now, or remembered).
  bool CompareNow(const CompareJob& job) const;
  // Whether zenz's sentence wins: remembered or computed now; with
  // `use_async` and a callback set, the comparison is queued for the worker
  // instead, and meanwhile the last decision for the same word at the same
  // place after the same left context answers (typing on decides again in
  // the background without flipping the display back), else the user word.
  bool ZenzWins(CompareJob job, bool use_async) const;
  // The greedy conversion of `key`. With `from_reading`, all of it from the
  // reading: spoken parts and user words are not kept. With `wait` (and
  // `use_async`), as the keystrokes decode it, but the last piece's own
  // result (KeystrokeGreedy) and the user words compared at once. With
  // `typing`, KeystrokeGreedy's.
  bool ConvertKeystroke(const ConversionRequest& request,
                        const std::string& key,
                        const prediction::Result& base,
                        const std::vector<std::string>& span_keys,
                        absl::string_view left_context,
                        absl::string_view preedit, bool use_async,
                        Aligned& top, Aligned& gated, bool no_wait = false,
                        bool peek = false, bool* refused = nullptr,
                        bool from_reading = false, bool wait = false,
                        bool typing = false) const;
  bool AppendTypedPiece(ZenzModel::GreedyResult g, const std::string& key,
                        const std::vector<std::string>& span_keys,
                        absl::string_view preedit, Aligned& top,
                        Aligned& gated) const;
  // Whether `spans`, a conversion by the model, read as their keys
  // (zenz::ReadsAsKeys with the dictionary's words, answers remembered);
  // true without a dictionary.
  bool AgreesWithReading(const std::vector<AlignedSpan>& spans) const;
  void CancelBackground() const;
  // The left context of every conversion: the application's surrounding
  // text, else the text committed just before.
  static absl::string_view LeftContext(const ConversionRequest& request);
  struct CompletionJob {
    std::string left, reading, display;
    std::function<void(Completion)> done;
    double threshold = 0;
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

  // The model, once loaded (never changed after): owned by `owned_model_`,
  // published to the other threads through `model_`.
  ZenzModel* model() const { return model_.load(std::memory_order_acquire); }
  void SetModel(std::unique_ptr<ZenzModel> model);
  std::unique_ptr<ZenzModel> owned_model_;
  std::atomic<ZenzModel*> model_{nullptr};
  // SetLearnedBias's, for a model still loading; guarded by async_->mutex.
  std::shared_ptr<const LearnedBias> learned_bias_;
  std::thread loader_;
  Options options_;
  const std::unique_ptr<Async> async_;
  const dictionary::UserDictionaryInterface* user_dictionary_ = nullptr;
  const dictionary::DictionaryInterface* dictionary_ = nullptr;
  // Whether runs of kanji could be read as their keys with dictionary_
  // (value, key -> answer; a run is checked again at every keystroke),
  // cleared when full.
  mutable absl::Mutex reading_mutex_;
  mutable absl::flat_hash_map<std::string, bool> readings_
      ABSL_GUARDED_BY(reading_mutex_);
};

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_ZENZ_SUPPLEMENTAL_MODEL_H_
