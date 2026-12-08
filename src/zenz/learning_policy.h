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

#ifndef MOZC_ZENZ_LEARNING_POLICY_H_
#define MOZC_ZENZ_LEARNING_POLICY_H_

// The one place that holds the numbers of zenz's learning
// (docs/design_doc/zenz_learning.md §5): how much the evidence of a
// context, the times a correction won and the times it lost there, pushes
// the output, in the unit the model's own scores have (nats of log
// probability; the bonus added to the logits of the tokens of a surface).
//
// The evidence says how sure the user's preference is: the estimate of the
// probability that the correction wins in the context is the
// Krichevsky-Trofimov one, theta = (wins + 1/2) / (wins + losses + 1); its
// log odds, in units of one correction made once (ln 3, the odds of
// theta = 3/4), is the support psi (0 where the wins and losses are
// as many or the losses more: nothing is pushed, the model decides). The
// size of one such push is the model's own measure: the gap it found
// between its output and the corrected one, plus a margin, never less than
// the least push.
//
//   delta = clamp(s0 * psi, 0, kMaxBonus)
//   s0    = max(kLeastPush * floor_weight, min(gap, kGapCap) + kMargin)
//           (the gap not measured: kLeastPush * floor_weight)

#include <cstddef>
#include <cstdint>

namespace mozc::zenz {

// How a correction fared in a context.
struct Evidence {
  uint32_t wins = 0;    // the correction was made (and the output was wrong)
  uint32_t losses = 0;  // what the correction chose was output and left out
};

namespace learning_policy {

// The most a count of the evidence counts (the store's saturation).
inline constexpr uint32_t kMaxCount = 10;
// The least push of a correction made once where the gap is not known: it
// is learned at once, as Mozc's learning.
inline constexpr double kLeastPush = 3.0;
// The gap measured sizes the push: the gap plus this margin, the gap at
// most kGapCap, so that a word the model almost never writes is not forced
// beyond reason.
inline constexpr double kMargin = 0.5;
inline constexpr double kGapCap = 8.0;
// The most a push is.
inline constexpr double kMaxBonus = 15.0;
// The bag of words of a context (the context tree): the grams of this many
// characters (hashed) of the sentence's reading, at most kMaxWords of them
// kept for a context; a context that matches by its words alone needs at
// least kMinSharedWords of them in the input's bag (measured on 1,229
// sentences: learned_bias_bag_bench, zenz_learning.md section 10.9), fewer
// where the words tell it from a context that says otherwise.
inline constexpr size_t kGramChars = 4;
inline constexpr size_t kMaxWords = 128;
inline constexpr uint32_t kMinSharedWords = 4;
// The weight of the least push (kLeastPush * weight) of a context that
// matches by its words alone: the smallest of 0.5 .. 2.0 that passes every
// probe of e2e_context_tree on both models (zenz_learning.md section 10.9).
inline constexpr double kWordsMatchWeight = 1.33;

// psi: the support of `evidence`, in [0, kMaxSupport].
double Support(Evidence evidence);
// The largest support (kMaxCount wins, no loss).
double MaxSupport();

// The bonus (>= 0) the evidence gives a surface whose correction measured
// `gap` (the model's log probability of its own output minus that of the
// corrected one; <= 0 or unknown: 0). `floor_weight` scales the least push
// by how well the context matches (the weights of the contexts until the
// context tree reads the evidence by the longest match instead).
double Bonus(Evidence evidence, double gap, double floor_weight = 1.0);

}  // namespace learning_policy
}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_LEARNING_POLICY_H_
