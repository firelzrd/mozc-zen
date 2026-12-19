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

#ifndef MOZC_ZENZ_ZENZ_MODEL_H_
#define MOZC_ZENZ_ZENZ_MODEL_H_

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "absl/synchronization/mutex.h"
#include "zenz/learned_bias.h"

namespace mozc::zenz {

// Kana-kanji conversion with a zenz model (GPT-2, GGUF) on llama.cpp.
// https://huggingface.co/Miwa-Keita (zenz-v3.x; CC-BY-SA 4.0)
//
// Prompt (zenz-v3; empty parts are omitted, right context needs v3.2):
//   <left context><right context><katakana><output></s>
//
// Thread-safe: calls are serialized by a mutex.
class ZenzModel {
 public:
  struct Options {
    int n_threads = 4;  // CPU threads
    // On the CPU, decode with fewer threads (at least 2) while other
    // programs keep CPUs busy: n_threads scaled by the share of CPUs left
    // free (zenz/cpu_load.h). Else always n_threads.
    bool adapt_threads = true;
    // GPU acceleration (Vulkan): the whole model on the GPU, if there is one
    // and llama.cpp's Vulkan backend loads; else (logged) the CPU.
    bool gpu = false;
    // The GPU chosen: its Vulkan name and PCI bus id (empty: automatic, a
    // discrete GPU first); one that is not there: automatic (logged).
    std::string gpu_device;
    std::string gpu_device_pci;
    // NPU acceleration (an AMD XDNA NPU, Linux; experimental): decoding on
    // the NPU engine when the GPU is not used, from npu_root (empty: the
    // "npu" directory next to libllama), one directory per model shape;
    // without a usable NPU, engine or runtime (logged), the CPU.
    bool npu = false;
    std::string npu_root;
    // Context characters kept from the left / right context.
    int max_left_context_chars = 40;
    int max_right_context_chars = 40;
  };

  struct Candidate {
    std::string value;
    // Log probability of the whole output including </s>.
    double log_prob = 0.0;
    // As GreedyResult::applied, per character of `value` (or empty).
    std::vector<AppliedRef> applied;
  };

  // Returns an error if MOZC_HAVE_LLAMA is not defined or loading fails.
  static absl::StatusOr<std::unique_ptr<ZenzModel>> Create(
      const std::string& gguf_path, const Options& options);

  ZenzModel(const ZenzModel&) = delete;
  ZenzModel& operator=(const ZenzModel&) = delete;
  ~ZenzModel();

  struct GreedyResult {
    std::string value;
    // Probability of each character of `value` (a character made of several
    // byte tokens gets their product; the end-of-output probability is not
    // included).
    std::vector<double> char_probs;
    // Of a result put together from an earlier one while the input is
    // decoded (ZenzSupplementalModel's interim results), the characters of
    // `value` the model did not write (the kana of the input added since);
    // one per character, or empty: none.
    std::vector<bool> unwritten;
    // Of a result decoded with a learned bias, per character of `value`
    // (or empty: none): what a learned surface the bias started wrote it by,
    // null where the model did (LearnedBias::Tracker::Applied). char_probs
    // stay the model's own.
    std::vector<AppliedRef> applied;
    // The input is too long for zenz (zenz_limits.h), or zenz writes
    // nothing for it that aligns to the reading: no result, and none will
    // come for this input (empty otherwise means stopped or failed).
    bool refused = false;
  };

  // Greedy decoding for live conversion, cheap enough for every keystroke:
  // the key/value cache of the previous call is reused for the common prompt
  // prefix, and the previous output is verified as a draft in one batch (its
  // longest prefix that greedy decoding would produce is accepted, decoding
  // continues from the first mismatch), so the result is exactly that of
  // plain greedy decoding.
  //
  // If `cancel` becomes true while decoding, returns an empty result early
  // (the cache stays consistent and serves as the draft next time).
  //
  // `segments`: Mozc's conversion of the reading, where the learned bias's
  // user dictionary words apply (MozcSegment; none: they do not).
  GreedyResult ConvertGreedy(absl::string_view left_context,
                             absl::string_view right_context,
                             absl::string_view reading,
                             const std::atomic<bool>* cancel = nullptr,
                             absl::Span<const MozcSegment> segments = {})
      ABSL_LOCKS_EXCLUDED(mutex_);

  // ConvertGreedy of another input (a completion's) that leaves the greedy
  // cache as it was: the keystrokes' next decode still reuses it.
  GreedyResult ConvertGreedyAside(absl::string_view left_context,
                                  absl::string_view right_context,
                                  absl::string_view reading,
                                  const std::atomic<bool>* cancel = nullptr)
      ABSL_LOCKS_EXCLUDED(mutex_);

  struct Prediction {
    std::string reading;  // hiragana (katakana-only words become hiragana)
    // Product of the characters' probabilities.
    double prob = 0.0;
  };
  // Predicts how the reading goes on after `reading` (hiragana, may be
  // empty): the model continues the input (as azooKey's input prediction),
  // greedily, up to and including the next punctuation (one right at the
  // start goes on to the next), at most `max_chars` characters. The greedy
  // cache stays (a sequence of its own is used).
  Prediction PredictReading(absl::string_view left_context,
                            absl::string_view reading, int max_chars,
                            const std::atomic<bool>* cancel = nullptr)
      ABSL_LOCKS_EXCLUDED(mutex_);

  // Beam search. `reading` is hiragana (other characters are passed as is).
  // Returns up to `beam_width` finished outputs, best first (with a learned
  // bias, SetLearnedBias, as the bias ranks them; log_prob is the model's).
  // `segments` as for ConvertGreedy.
  std::vector<Candidate> Convert(absl::string_view left_context,
                                 absl::string_view right_context,
                                 absl::string_view reading, int beam_width,
                                 absl::Span<const MozcSegment> segments = {})
      ABSL_LOCKS_EXCLUDED(mutex_);

  // Computes Convert's beam search ahead, for a background thread while
  // the input pauses: gives way to any other call (between two decodes;
  // on the NPU, a pass) and stops when `cancel` becomes true, keeping what
  // it did; a later call for the same input goes on from there. Convert
  // for that input then returns at once (finished) or goes on from there.
  // Returns whether the search is finished. One search is kept (the
  // latest input, Convert's too); calls that need its cache entries drop
  // it while it is under way, a finished one stays.
  bool SpeculateConvert(absl::string_view left_context,
                        absl::string_view right_context,
                        absl::string_view reading, int beam_width,
                        const std::atomic<bool>* cancel = nullptr,
                        absl::Span<const MozcSegment> segments = {})
      ABSL_LOCKS_EXCLUDED(mutex_);

  // Beam searches started since loading (or since WarmUp; one Convert or
  // SpeculateConvert reuses for its input is not counted): for tests.
  int BeamSearchesForTest() ABSL_LOCKS_EXCLUDED(mutex_);
  // The last ConvertGreedy's prompt: its tokens decoded (not reused from the
  // greedy cache) and all of them.
  std::pair<size_t, size_t> PromptDecodedForTest() ABSL_LOCKS_EXCLUDED(mutex_);

  // Log probabilities of `values`, conversions of `reading` (each tokenized
  // as text and followed by the end of the output), counted from the first
  // output token where they differ from one another (from the first output
  // token for a single value): what decides between them. The greedy
  // cache's entries for the common prefix are reused, and the cache is left
  // as it was (the decoding uses a scratch sequence, always removed again).
  // Empty on failure.
  std::vector<double> ScoreTails(absl::string_view left_context,
                                 absl::string_view right_context,
                                 absl::string_view reading,
                                 absl::Span<const std::string> values)
      ABSL_LOCKS_EXCLUDED(mutex_);

  // Log probability of the whole output `value` (ScoreTails of one value);
  // NaN on failure.
  double Score(absl::string_view left_context, absl::string_view right_context,
               absl::string_view reading, absl::string_view value)
      ABSL_LOCKS_EXCLUDED(mutex_);

  // Runs each kind of decoding once, as the calls above do (a prompt with
  // left context in one batch, greedy steps, draft verification, scoring,
  // reading prediction, and batches of each
  // size class the GPU kernels are specialised for), so that the first real
  // calls do not pay for what a first use costs: GPU pipelines compiled
  // (with an empty shader cache), model pages read from disk. Leaves the
  // model as after loading. Gives way to any other call at once (on the
  // GPU, after the decode under way, which may be compiling pipelines), and
  // stops when `cancel` becomes true; never runs again once another call
  // has been made. Returns whether it ran to the end. For a background
  // thread right after loading.
  bool WarmUp(const std::atomic<bool>* cancel = nullptr)
      ABSL_LOCKS_EXCLUDED(mutex_);

  // Decodes with `bias` (learned_bias.h) from now on: greedy decoding
  // (ConvertGreedy) and the beam search (Convert, SpeculateConvert) push
  // its surfaces. It changes which tokens are chosen only: every score
  // returned (log_prob, char_probs) is the model's own, without the bonus.
  // ScoreTails, Score and PredictReading do not use it. Null or empty: none
  // (decoding as without it). Forgets the results it may have changed. Waits
  // for a warm-up under way (it does not stop one).
  void SetLearnedBias(std::shared_ptr<const LearnedBias> bias)
      ABSL_LOCKS_EXCLUDED(mutex_);

  // Which model file this is (ModelIdentityOf of the path it was created
  // from; 0 for a model of no file): what a learned score gap was measured
  // with (learned_bias.h, LearnedContext::gap_model).
  uint64_t identity() const { return identity_; }

  // Whether decoding runs on the NPU engine.
  bool UsesNpu() ABSL_LOCKS_EXCLUDED(mutex_);
  // Closes the NPU engine's context (after the call under way; a
  // speculation gives way) and goes on with llama.cpp on the CPU: for a
  // model that hands the NPU to its successor (NPU hardware contexts are
  // few). Returns whether it had one.
  bool ReleaseNpu() ABSL_LOCKS_EXCLUDED(mutex_);

 private:
  struct Impl;
  explicit ZenzModel(std::unique_ptr<Impl> impl);

  // Whether to stop between two decodes.
  using Stop = std::function<bool()>;
  // The calls with the mutex held.
  std::vector<Candidate> ConvertLocked(
      absl::string_view left_context, absl::string_view right_context,
      absl::string_view reading, int beam_width, const Stop& stop,
      absl::Span<const MozcSegment> segments = {})
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  GreedyResult ConvertGreedyLocked(
      absl::string_view left_context, absl::string_view right_context,
      absl::string_view reading, const Stop& stop,
      absl::Span<const MozcSegment> segments = {})
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  Prediction PredictReadingLocked(absl::string_view left_context,
                                  absl::string_view reading, int max_chars,
                                  const Stop& stop)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  std::vector<double> ScoreTailsLocked(absl::string_view left_context,
                                       absl::string_view right_context,
                                       absl::string_view reading,
                                       absl::Span<const std::string> values,
                                       const Stop& stop)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  absl::Mutex mutex_;
  std::unique_ptr<Impl> impl_ ABSL_GUARDED_BY(mutex_);
  uint64_t identity_ = 0;
  // Set by every call but WarmUp, before it waits for the mutex: a warm-up
  // running stops.
  std::atomic<bool> called_{false};
  // Calls (but WarmUp and SpeculateConvert) waiting for the mutex or
  // running: a speculation running gives way.
  std::atomic<int> waiting_{0};
};

// Hiragana -> katakana (zenz takes katakana input).
std::string HiraganaToKatakana(absl::string_view s);

// A number that tells a model file from another (FNV-1a of its file name and
// size); 0 if the file cannot be looked at. The same on every platform and
// run: it is stored.
uint64_t ModelIdentityOf(const std::string& gguf_path);

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_ZENZ_MODEL_H_
