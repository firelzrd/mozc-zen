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

// The cost of the matcher with a realistic store (zenz_learning.md section
// 10.7): the time of one decode's tracker (its set-up for a 40-character
// reading and the targets at each of the 40 characters the output writes),
// with 5,000 and 20,000 learned entries of up to three contexts, each with
// the bag of words of its sentence. Printed; bounded far below the budget
// of one keystroke of live conversion (1 ms for the learning, §0: a decode
// runs a tracker for the greedy output and one for each beam, the bounds
// here are per tracker).

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "base/util.h"
#include "testing/gunit.h"
#include "zenz/learned_bias.h"
#include "zenz/learning_policy.h"

namespace mozc::zenz {
namespace {

// A sentence of `length` characters of common kana, made by `rng`.
std::string Sentence(std::mt19937& rng, size_t length) {
  static const std::vector<std::string> kKana = Util::SplitStringToUtf8Chars(
      "あいうえおかきくけこさしすせそたちつてとなにぬねのはひふへほまみむめもやゆよらりるれろわをんがぎぐげござじずぜぞだでどばびぶべぼ");
  std::string out;
  for (size_t i = 0; i < length; ++i) out += kKana[rng() % kKana.size()];
  return out;
}

std::shared_ptr<const LearnedBias> StoreOf(size_t entries, std::mt19937& rng) {
  std::vector<LearnedEntry> out;
  for (size_t i = 0; i < entries; ++i) {
    const std::string sentence = Sentence(rng, 30 + rng() % 40);
    const std::vector<std::string> c = Util::SplitStringToUtf8Chars(sentence);
    const size_t n = 2 + rng() % 4;
    const size_t at = rng() % (c.size() - n);
    LearnedEntry e;
    for (size_t k = 0; k < n; ++k) e.reading += c[at + k];
    e.original = "X";
    e.surface = "Y" + std::to_string(i);
    e.kind = i % 3 == 0 ? LearnedKind::kName : LearnedKind::kHomophone;
    e.triggered = e.kind == LearnedKind::kHomophone;
    for (int k = 0; k < 1 + static_cast<int>(rng() % 3); ++k) {
      LearnedContext ctx;
      for (size_t j = at > 4 ? at - 4 : 0; j < at; ++j) ctx.left += c[j];
      for (size_t j = at + n; j < c.size() && j < at + n + 12; ++j) {
        ctx.right += c[j];
      }
      ctx.words = ReadingGrams(sentence, e.reading, learning_policy::kMaxWords);
      e.contexts.push_back(std::move(ctx));
    }
    out.push_back(std::move(e));
  }
  return std::make_shared<const LearnedBias>(std::move(out));
}

// Microseconds of the median decode of a 40-character reading.
double MedianMicroseconds(const std::shared_ptr<const LearnedBias>& bias,
                          std::mt19937& rng) {
  std::vector<double> times;
  for (int rep = 0; rep < 101; ++rep) {
    const std::string reading = Sentence(rng, 40);
    const std::vector<std::string> c = Util::SplitStringToUtf8Chars(reading);
    const auto t0 = std::chrono::steady_clock::now();
    LearnedBias::Tracker tracker(bias, reading);
    size_t targets = 0;
    for (const std::string& ch : c) {
      targets += tracker.Targets(ch).size();
      tracker.Append(ch, ch);
    }
    const auto t1 = std::chrono::steady_clock::now();
    (void)targets;
    times.push_back(
        std::chrono::duration<double, std::micro>(t1 - t0).count());
  }
  std::sort(times.begin(), times.end());
  return times[times.size() / 2];
}

TEST(LearnedBiasCostTest, ADecodeWithARealisticStoreCostsMicroseconds) {
  std::mt19937 rng(11);
  for (const size_t entries : {5000u, 20000u}) {
    const std::shared_ptr<const LearnedBias> bias = StoreOf(entries, rng);
    const double us = MedianMicroseconds(bias, rng);
    std::cout << entries << " entries: " << us
              << " us per tracker (set-up and 40 characters)\n";
    // One tracker of one decode; far below the 1 ms of a keystroke.
    EXPECT_LT(us, 1000.0) << entries << " entries";
  }
}

}  // namespace
}  // namespace mozc::zenz
