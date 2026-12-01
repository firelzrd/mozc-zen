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

#include "session/live_commit.h"

#include <string>

#include "testing/gunit.h"
#include "zenz/zenz_limits.h"

namespace mozc::session {
namespace {

std::string Kana(int n) {
  std::string s;
  for (int i = 0; i < n; ++i) s += "あ";
  return s;
}

TEST(LiveCommitTest, TriggerAndKeep) {
  EXPECT_EQ(LiveCommitTrigger(), zenz::kMaxReadingWeight - 9);
  EXPECT_EQ(LiveCommitKeep(), zenz::kMaxReadingWeight / 2);
}

TEST(LiveCommitTest, WeightAfter) {
  EXPECT_EQ(WeightAfter("あいうえお", 2), 3);
  EXPECT_EQ(WeightAfter("あ漢字", 1), 6);
  EXPECT_EQ(WeightAfter("あ", 5), 0);
}

TEST(LiveCommitTest, SentenceEndsFirstThenCommasKeepingTheMost) {
  // 50 kana. 20 kana、 20 kana。 30 kana (weights 1 each)
  const std::string q =
      Kana(50) + "。" + Kana(20) + "、" + Kana(20) + "。" + Kana(30);
  const LiveCommitPlan plan = PlanLiveCommit(q, 60);
  // the rest after each cut weighs at most 60
  for (const size_t cut : plan.marks) EXPECT_LE(WeightAfter(q, cut), 60);
  ASSERT_FALSE(plan.marks.empty());
  // a sentence end first: after the second 。 (the first leaves 72), then
  // the comma (leaving 51)
  ASSERT_EQ(plan.marks.size(), 2u);
  EXPECT_EQ(plan.marks[0], 93u);
  EXPECT_EQ(plan.marks[1], 72u);
  EXPECT_EQ(plan.min_cut, 63u);
  EXPECT_EQ(WeightAfter(q, plan.min_cut), 60);
}

TEST(LiveCommitTest, NoPunctuation) {
  const std::string q = Kana(130);
  const LiveCommitPlan plan = PlanLiveCommit(q, 60);
  EXPECT_TRUE(plan.marks.empty());
  EXPECT_EQ(plan.min_cut, 70u);
}

TEST(LiveCommitTest, HeavyCharacters) {
  // kanji (from voice) weigh their bytes: 30 kanji = 90
  std::string q;
  for (int i = 0; i < 30; ++i) q += "漢";
  const LiveCommitPlan plan = PlanLiveCommit(q, 60);
  EXPECT_EQ(plan.min_cut, 10u);
  EXPECT_EQ(WeightAfter(q, plan.min_cut), 60);
}

TEST(LiveCommitTest, AlreadyWithin) {
  const LiveCommitPlan plan = PlanLiveCommit(Kana(40), 60);
  EXPECT_EQ(plan.min_cut, 0u);
}

}  // namespace
}  // namespace mozc::session
