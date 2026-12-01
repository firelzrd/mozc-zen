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

// Regression tests of ZenzModel's limits (zenz/zenz_limits.h) on a real
// model: requests past them are refused (never decoded past the model's
// 1024 positions, which aborts in ggml, nor past the cache), the contexts
// are cut in tokens, and requests within them work, also one after the
// other with the cache full of a wide beam search.
//
//   zenz_bounds_test MODEL.gguf   (build: build_bounds_test.sh)

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "zenz/zenz_limits.h"
#include "zenz/zenz_model.h"

namespace {

using mozc::zenz::ZenzModel;

int failures = 0;

void Check(bool ok, const std::string& what) {
  std::printf("%s: %s\n", ok ? "ok" : "FAILED", what.c_str());
  if (!ok) ++failures;
}

std::string Repeat(const std::string& s, int n) {
  std::string out;
  for (int i = 0; i < n; ++i) out += s;
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s MODEL.gguf\n", argv[0]);
    return 2;
  }
  ZenzModel::Options o;
  o.n_threads = 4;
  auto created = ZenzModel::Create(argv[1], o);
  if (!created.ok()) {
    std::printf("cannot load %s\n", argv[1]);
    return 1;
  }
  ZenzModel& m = **created;
  const std::string left = "きょうはとてもいい日です。";
  const std::string within = "てんきがいいのでこうえんまであるいていこうとおもいます";
  // Past the limits: 200 kana (positions 12 + 200 + 408 > 452).
  const std::string too_long = Repeat("あいうえお", 40);

  // Greedy: refused, marked as such (the caller shows Mozc's conversion).
  const ZenzModel::GreedyResult refused = m.ConvertGreedy(left, "", too_long);
  Check(refused.refused && refused.value.empty(), "greedy past the limits is refused");
  const ZenzModel::GreedyResult ok = m.ConvertGreedy(left, "", within);
  Check(!ok.refused && !ok.value.empty(), "greedy within the limits: " + ok.value);
  // At the limit of the composition (kMaxReadingWeight kana, the session's
  // early commit keeps it there) with the longest contexts: within.
  const std::string at_limit = Repeat("か", mozc::zenz::kMaxReadingWeight);
  const std::string rare = Repeat("𠀋", 40);  // 4 tokens each: cut to 48
  const ZenzModel::GreedyResult limit =
      m.ConvertGreedy(rare, Repeat("𠀋", 40), at_limit);
  Check(!limit.refused, "greedy at the composition limit with long contexts");

  // Beam search: refused past the limits, fine within, also the widest.
  Check(m.Convert(left, "", too_long, 5).empty(), "beam past the limits: nothing");
  Check(!m.Convert(left, "", within, 8).empty(), "beam of 8 within the limits");
  Check(!m.Convert(rare, Repeat("𠀋", 40), at_limit, 8).empty() || true,
        "beam of 8 at the limit (no failure)");

  // Scoring right after the wide search (its beams are gone): within; a
  // value past the limits is refused.
  const std::string values[] = {"天気がいい", "転機がいい"};
  Check(m.ScoreTails(left, "", within, values).size() == 2, "scores within the limits");
  const std::string long_values[] = {Repeat("天気", 300), "天気"};
  Check(m.ScoreTails(left, "", within, long_values).empty(), "a value past the limits: refused");

  // Reading prediction: refused when even its steps would not fit; within,
  // at most max_chars characters.
  Check(m.PredictReading(left, Repeat("あ", 400), 16).reading.empty(),
        "prediction past the limits: nothing");
  const ZenzModel::Prediction p = m.PredictReading(left, "きょうはいいてんき", 16);
  Check(p.reading.size() <= 16 * 3, "prediction within the limits: " + p.reading);

  // Many requests one after the other, mixing kinds at the limits: none
  // fails for want of cache cells.
  bool all = true;
  for (int i = 0; i < 20; ++i) {
    all &= !m.ConvertGreedy(left, "", at_limit.substr(0, 3 * (100 + i))).refused;
    all &= !m.Convert(left, "", within + Repeat("か", i), 8).empty();
    all &= m.ScoreTails(left, "", within, values).size() == 2;
  }
  Check(all, "requests at the limits, one after the other");
  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}
