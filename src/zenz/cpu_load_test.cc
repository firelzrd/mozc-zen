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

#include "zenz/cpu_load.h"

#include <optional>

#include "testing/gunit.h"

namespace mozc::zenz {
namespace {

TEST(CpuLoadTest, FreeCpusCountsIdleAndOwnTime) {
  // 16 CPUs for 0.5 s: 2 s idle, 1 s ours: 6 CPUs free.
  const CpuTimes before = {.wall = 10, .idle = 100, .own = 3};
  const CpuTimes after = {.wall = 10.5, .idle = 102, .own = 4};
  EXPECT_DOUBLE_EQ(FreeCpus(before, after, 16), 6);
}

TEST(CpuLoadTest, FreeCpusIsWithinTheMachine) {
  const CpuTimes before = {.wall = 1, .idle = 0, .own = 0};
  EXPECT_DOUBLE_EQ(FreeCpus(before, {.wall = 2, .idle = 20, .own = 1}, 16),
                   16);
  EXPECT_DOUBLE_EQ(FreeCpus(before, {.wall = 2, .idle = -1, .own = 0}, 16),
                   0);
  // No time elapsed: all free.
  EXPECT_DOUBLE_EQ(FreeCpus(before, before, 16), 16);
}

TEST(CpuLoadTest, ThreadsScaleWithTheFreeShare) {
  // 8 cores, 16 logical CPUs (the default: one thread per core).
  EXPECT_EQ(ThreadsForFreeCpus(16, 16, 8), 8);
  EXPECT_EQ(ThreadsForFreeCpus(15, 16, 8), 8);  // a little background work
  EXPECT_EQ(ThreadsForFreeCpus(8, 16, 8), 4);
  EXPECT_EQ(ThreadsForFreeCpus(6, 16, 8), 3);
  EXPECT_EQ(ThreadsForFreeCpus(4, 16, 8), 2);
  EXPECT_EQ(ThreadsForFreeCpus(1, 16, 8), 2);  // at least 2
  EXPECT_EQ(ThreadsForFreeCpus(0, 16, 8), 2);
  EXPECT_EQ(ThreadsForFreeCpus(20, 16, 8), 8);
  // 4 cores, 4 logical CPUs.
  EXPECT_EQ(ThreadsForFreeCpus(2, 4, 4), 2);
  EXPECT_EQ(ThreadsForFreeCpus(3.5, 4, 4), 4);
}

TEST(CpuLoadTest, TwoThreadsOrLessStay) {
  EXPECT_EQ(ThreadsForFreeCpus(0, 16, 2), 2);
  EXPECT_EQ(ThreadsForFreeCpus(16, 16, 1), 1);
  EXPECT_EQ(ThreadsForFreeCpus(0, 16, 0), 1);
  CpuThreads threads(1);
  EXPECT_EQ(threads.Next(), 1);
}

TEST(CpuLoadTest, StartsWithAllThreads) {
  CpuThreads threads(8);
  EXPECT_EQ(threads.Next(), 8);
  const int n = threads.Next();  // within the window: unchanged
  EXPECT_EQ(n, 8);
}

TEST(CpuLoadTest, ThisMachine) {
  EXPECT_GE(LogicalCpus(), 1);
#if defined(__linux__) || defined(_WIN32)
  const std::optional<CpuTimes> t = ReadCpuTimes();
  ASSERT_TRUE(t.has_value());
  EXPECT_GT(t->wall, 0);
  EXPECT_GE(t->idle, 0);
  EXPECT_GE(t->own, 0);
#endif
}

}  // namespace
}  // namespace mozc::zenz
