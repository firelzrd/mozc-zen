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

// How often the bag of words of a context (zenz_learning.md section 10)
// makes a correction apply in a sentence that has nothing to do with the one
// it was made in, and how often in a sentence that has to do with it; and
// what the matcher costs per decode.
//
//   learned_bias_bag_bench READINGS.txt
//
// READINGS.txt: one sentence reading (hiragana) per line. For a few hundred
// units (frequent readings of 3 to 5 characters: stand-ins for homophones)
// a correction is made in one sentence; the same unit in the other sentences
// that have it is where the correction must not apply. The related
// sentences are made of the sentence with one side replaced.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "base/util.h"
#include "zenz/learned_bias.h"
#include "zenz/learning_policy.h"

namespace mozc::zenz {
namespace {

std::vector<std::string> Chars(const std::string& s) {
  return Util::SplitStringToUtf8Chars(s);
}
std::string Join(const std::vector<std::string>& v, size_t b, size_t e) {
  std::string out;
  for (size_t i = b; i < e && i < v.size(); ++i) out += v[i];
  return out;
}

// The bag with grams of `n` characters (the bench's own, to choose n): the
// grams over the unit's own reading and the function words only are left out
// as ReadingGrams leaves them.
std::vector<uint32_t> GramsN(const std::string& sentence,
                             const std::string& own, size_t n) {
  const std::vector<std::string> c = Chars(sentence);
  const std::vector<std::string> o = Chars(own);
  std::vector<bool> cut(c.size(), false);
  for (size_t i = 0; i + o.size() <= c.size(); ++i) {
    if (std::equal(o.begin(), o.end(), c.begin() + i)) {
      std::fill(cut.begin() + i, cut.begin() + i + o.size(), true);
    }
  }
  std::vector<uint32_t> out;
  for (size_t i = 0; i + n <= c.size(); ++i) {
    bool skip = false;
    for (size_t k = 0; k < n; ++k) skip |= cut[i + k];
    const std::string g = Join(c, i, i + n);
    if (skip || IsFunctionWordsOnly(g)) continue;
    uint32_t h = 2166136261u;
    for (const unsigned char b : g) {
      h ^= b;
      h *= 16777619u;
    }
    out.push_back(h);
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

LearnedEntry MakeEntry(const std::string& unit, const std::string& sentence,
                       bool with_words) {
  LearnedEntry e;
  e.reading = unit;
  e.original = "X";
  e.surface = "Y";
  e.kind = LearnedKind::kHomophone;
  e.triggered = false;
  const std::vector<std::string> c = Chars(sentence);
  const size_t at = sentence.find(unit);
  const size_t p = Util::CharsLen(sentence.substr(0, at));
  const size_t n = Util::CharsLen(unit);
  LearnedContext ctx;
  ctx.left = Join(c, p >= 4 ? p - 4 : 0, p);
  ctx.right = Join(c, p + n, p + n + 12);
  if (with_words) ctx.words = ReadingGrams(sentence, unit, 128);
  e.contexts.push_back(std::move(ctx));
  return e;
}

// Whether the entry (of `unit`) applies where `unit` first stands in
// `sentence`, the output having written the characters before it.
bool Applies(const std::shared_ptr<const LearnedBias>& bias,
             const std::string& sentence, const std::string& unit) {
  const size_t at = sentence.find(unit);
  if (at == std::string::npos) return false;
  const std::vector<std::string> c = Chars(sentence);
  const size_t p = Util::CharsLen(sentence.substr(0, at));
  LearnedBias::Tracker t(bias, sentence);
  for (size_t i = 0; i < p; ++i) t.Append(c[i], c[i]);
  return !t.Targets("").empty();
}

}  // namespace
}  // namespace mozc::zenz

int main(int argc, char** argv) {
  using namespace mozc::zenz;
  if (argc < 2) return 2;
  std::vector<std::string> sentences;
  {
    std::ifstream in(argv[1]);
    for (std::string line; std::getline(in, line);) {
      if (mozc::Util::CharsLen(line) >= 20) sentences.push_back(line);
    }
  }
  std::mt19937 rng(7);
  // Units: substrings of 3 to 5 characters in at least 12 sentences.
  std::map<std::string, std::vector<int>> where;
  for (size_t s = 0; s < sentences.size(); ++s) {
    const std::vector<std::string> c = Chars(sentences[s]);
    std::map<std::string, bool> seen;
    for (size_t i = 0; i < c.size(); ++i) {
      for (size_t n = 3; n <= 5 && i + n <= c.size(); ++n) {
        const std::string u = Join(c, i, i + n);
        if (!seen[u]) {
          seen[u] = true;
          where[u].push_back(static_cast<int>(s));
        }
      }
    }
  }
  std::vector<std::string> units;
  for (const auto& [u, v] : where) {
    if (v.size() >= 12 && !IsFunctionWordsOnly(u)) units.push_back(u);
  }
  std::shuffle(units.begin(), units.end(), rng);
  if (units.size() > 300) units.resize(300);
  std::printf("%zu sentences, %zu units\n", sentences.size(), units.size());

  constexpr int kMaxK = 6;
  struct Acc {
    long neg_total = 0, neg_ge[kMaxK + 1] = {}, neg_frac[11] = {};
    long pos_total = 0, p1_ge[kMaxK + 1] = {}, p2_ge[kMaxK + 1] = {};
    long p1_frac[11] = {}, p2_frac[11] = {};
  };
  Acc acc[6];  // n = 3, 4, 5
  long applies_words = 0, applies_nowords = 0, applies_total = 0;
  for (const std::string& u : units) {
    const std::vector<int>& sents = where[u];
    const int learned = sents[rng() % sents.size()];
    const std::string& L = sentences[learned];
    const LearnedEntry with = MakeEntry(u, L, true);
    const auto bias_w = std::make_shared<const LearnedBias>(
        std::vector<LearnedEntry>{with});
    const auto bias_n = std::make_shared<const LearnedBias>(
        std::vector<LearnedEntry>{MakeEntry(u, L, false)});
    const std::vector<std::string> lc = Chars(L);
    const size_t at = L.find(u);
    const size_t p = mozc::Util::CharsLen(L.substr(0, at));
    const size_t n = mozc::Util::CharsLen(u);
    std::vector<std::string> p1s, p2s;
    for (int rep = 0; rep < 4; ++rep) {
      const std::string& other = sentences[rng() % sentences.size()];
      const std::vector<std::string> oc = Chars(other);
      p1s.push_back(Join(lc, 0, p + n) + Join(oc, 0, 20));
      p2s.push_back(Join(oc, 0, 20) + u + Join(lc, p + n + 12, lc.size()));
    }
    for (size_t g = 3; g <= 5; ++g) {
      Acc& a = acc[g];
      const std::vector<uint32_t> words = GramsN(L, u, g);
      const double total = std::max<size_t>(words.size(), 1);
      auto bump = [&](const std::string& S, long* ge, long* frac) {
        const size_t shared = SharedWords(words, GramsN(S, "", g));
        for (int k = 1; k <= kMaxK; ++k) ge[k] += shared >= k;
        for (int f = 1; f <= 10; ++f) frac[f] += shared >= f * 0.05 * total;
      };
      for (const int s : sents) {
        if (s == learned) continue;
        ++a.neg_total;
        bump(sentences[s], a.neg_ge, a.neg_frac);
      }
      for (size_t r = 0; r < p1s.size(); ++r) {
        ++a.pos_total;
        bump(p1s[r], a.p1_ge, a.p1_frac);
        bump(p2s[r], a.p2_ge, a.p2_frac);
      }
    }
    for (const int s : sents) {
      if (s == learned) continue;
      ++applies_total;
      applies_words += Applies(bias_w, sentences[s], u);
      applies_nowords += Applies(bias_n, sentences[s], u);
    }
  }
  for (size_t g = 3; g <= 5; ++g) {
    const Acc& a = acc[g];
    std::printf("== grams of %zu characters ==\n", g);
    for (int k = 1; k <= kMaxK; ++k) {
      std::printf("shared >= %d      false %6.2f%%   related head %6.2f%%  "
                  "tail %6.2f%%\n",
                  k, 100.0 * a.neg_ge[k] / a.neg_total,
                  100.0 * a.p1_ge[k] / a.pos_total,
                  100.0 * a.p2_ge[k] / a.pos_total);
    }
    for (int f = 1; f <= 10; f += 1) {
      std::printf("shared >= %2d%% of the bag  false %6.2f%%   head %6.2f%%  "
                  "tail %6.2f%%\n",
                  f * 5, 100.0 * a.neg_frac[f] / a.neg_total,
                  100.0 * a.p1_frac[f] / a.pos_total,
                  100.0 * a.p2_frac[f] / a.pos_total);
    }
  }
  std::printf(
      "applies (tracker, kMinSharedWords=%u): with words %ld, without %ld, of "
      "%ld unrelated sentences (the words alone: %ld = %.2f%%)\n",
      learning_policy::kMinSharedWords, applies_words, applies_nowords,
      applies_total, applies_words - applies_nowords,
      100.0 * (applies_words - applies_nowords) / applies_total);
  // The weight of a words-only match (learned_bias.cc kWordsOnly) scales the
  // least push, the push where the gap is smaller; it does not change which
  // sentences match (the rates above). The push in nats (log probability)
  // for the weights swept, for a correction made once, with no gap known
  // and with gaps of 1, 3 and 6 nats the model found.
  std::printf("push in nats of a words-only match (1 win), by weight:\n");
  std::printf("weight  no gap   gap 1   gap 3   gap 6\n");
  for (const double w : {0.5, 0.67, 1.0, 1.33, 1.67, 2.0}) {
    using learning_policy::Bonus;
    std::printf("%5.2f  %6.2f  %6.2f  %6.2f  %6.2f\n", w,
                Bonus({1, 0}, 0.0, w), Bonus({1, 0}, 1.0, w),
                Bonus({1, 0}, 3.0, w), Bonus({1, 0}, 6.0, w));
  }
  return 0;
}
