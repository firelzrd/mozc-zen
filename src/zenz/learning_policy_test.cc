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

#include <cstdint>

#include "testing/gunit.h"

namespace mozc::zenz {
namespace {

using learning_policy::Bonus;
using learning_policy::kMaxBonus;
using learning_policy::MaxSupport;
using learning_policy::Support;

TEST(LearningPolicyTest, ACorrectionMadeOnceIsOneUnit) {
  EXPECT_NEAR(Support({1, 0}), 1.0, 1e-12);
  // The least push where no gap is known, the gap and a margin where it is.
  EXPECT_NEAR(Bonus({1, 0}, 0.0), 3.0, 1e-12);
  EXPECT_NEAR(Bonus({1, 0}, 1.0), 3.0, 1e-12);
  EXPECT_NEAR(Bonus({1, 0}, 5.0), 5.5, 1e-12);
  EXPECT_NEAR(Bonus({1, 0}, 20.0), 8.5, 1e-12);
  // A gap far above the cap (51.4: the width audit's ｺﾝﾋﾟｭｰﾀ on XSmall) is
  // counted as the cap, and no support lifts the push past the largest.
  EXPECT_NEAR(Bonus({1, 0}, 51.4), 8.5, 1e-12);
  EXPECT_NEAR(Bonus({1, 0}, 1e9), 8.5, 1e-12);
  EXPECT_LE(Bonus({10, 0}, 51.4), kMaxBonus);
  EXPECT_LE(Bonus({10, 0}, 1e9), kMaxBonus);
}

TEST(LearningPolicyTest, AsManyLossesAsWinsPushesNothing) {
  EXPECT_EQ(Support({1, 1}), 0.0);
  EXPECT_EQ(Support({4, 4}), 0.0);
  EXPECT_EQ(Bonus({1, 1}, 6.0), 0.0);
  // More losses than wins: not pushed either (a negative push is not made).
  EXPECT_EQ(Support({1, 3}), 0.0);
  EXPECT_EQ(Bonus({0, 0}, 6.0), 0.0);
}

TEST(LearningPolicyTest, RepeatedCorrectionsStrengthenWithDiminishingReturns) {
  double previous = 0.0;
  double previous_step = 1e9;
  for (uint32_t n = 1; n <= 10; ++n) {
    const double support = Support({n, 0});
    EXPECT_GT(support, previous) << n;
    if (n > 1) EXPECT_LT(support - previous, previous_step) << n;
    previous_step = support - previous;
    previous = support;
  }
  EXPECT_NEAR(Support({10, 0}), MaxSupport(), 1e-12);
  // The count saturates.
  EXPECT_NEAR(Support({50, 0}), MaxSupport(), 1e-12);
  EXPECT_NEAR(MaxSupport(), 2.7712, 1e-3);
}

TEST(LearningPolicyTest, TheBonusIsBoundedAndMonotone) {
  for (const double gap : {0.0, 2.0, 8.0, 30.0}) {
    for (uint32_t wins = 0; wins <= 12; ++wins) {
      double previous = -1.0;
      for (uint32_t losses = 12; losses + 1 > 0; --losses) {
        const double bonus = Bonus({wins, losses}, gap);
        EXPECT_GE(bonus, 0.0);
        EXPECT_LE(bonus, kMaxBonus);
        // Fewer losses never push less.
        EXPECT_GE(bonus, previous);
        previous = bonus;
      }
    }
  }
  // More wins never push less.
  for (uint32_t losses = 0; losses <= 3; ++losses) {
    double previous = -1.0;
    for (uint32_t wins = 0; wins <= 12; ++wins) {
      const double bonus = Bonus({wins, losses}, 5.0);
      EXPECT_GE(bonus, previous);
      previous = bonus;
    }
  }
}

TEST(LearningPolicyTest, TheFloorWeightScalesTheLeastPushOnly) {
  EXPECT_NEAR(Bonus({1, 0}, 0.0, 0.67), 3.0 * 0.67, 1e-12);
  EXPECT_NEAR(Bonus({1, 0}, 5.0, 0.67), 5.5, 1e-12);
  EXPECT_EQ(Bonus({1, 0}, 5.0, 0.0), 5.5);
  EXPECT_EQ(Bonus({1, 0}, 0.0, 0.0), 0.0);
}

}  // namespace
}  // namespace mozc::zenz
