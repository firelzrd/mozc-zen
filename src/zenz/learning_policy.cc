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

#include "zenz/learning_policy.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mozc::zenz::learning_policy {
namespace {

// The log odds of theta = 3/4: the support of a correction made once.
const double kOneCorrection = std::log(3.0);

}  // namespace

double Support(Evidence evidence) {
  const double wins = std::min(evidence.wins, kMaxCount);
  const double losses = std::min(evidence.losses, kMaxCount);
  // logit of the Krichevsky-Trofimov estimate.
  const double log_odds = std::log((wins + 0.5) / (losses + 0.5));
  return std::clamp(log_odds / kOneCorrection, 0.0, MaxSupport());
}

double MaxSupport() {
  return std::log((kMaxCount + 0.5) / 0.5) / kOneCorrection;
}

double Bonus(Evidence evidence, double gap, double floor_weight) {
  const double least = kLeastPush * floor_weight;
  const double sized = std::min(gap, kGapCap) + kMargin;
  const double s0 = gap > 0.0 ? std::max(least, sized) : least;
  return std::clamp(s0 * Support(evidence), 0.0, kMaxBonus);
}

}  // namespace mozc::zenz::learning_policy
