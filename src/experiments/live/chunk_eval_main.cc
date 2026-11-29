// Copyright 2010-2021, Google Inc.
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
//     * Neither the name of Google Inc. nor the names of its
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


// Long input: zenz greedy conversion of the whole reading vs piece by piece
// (cut after punctuation, and in runs longer than --max_piece characters at
// the next --max_piece boundary), each piece with everything before it as
// left context. Reads "id<TAB>left<TAB>reading" lines; prints
// "id<TAB>whole<TAB>pieces<TAB>ms whole<TAB>ms last piece".
//   chunk_eval_main --model=zenz.gguf < readings.tsv

#include <chrono>
#include <iostream>
#include <string>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/strings/str_split.h"
#include "base/strings/unicode.h"
#include "zenz/zenz_model.h"

ABSL_FLAG(std::string, model, "", "zenz GGUF model");
ABSL_FLAG(int, threads, 4, "threads");
ABSL_FLAG(int, max_piece, 0, "cut runs without punctuation (0: never)");
ABSL_FLAG(bool, sentence_end_only, false, "cut only after 。！？");
ABSL_FLAG(int, min_tail, 0,
          "cut after 、 only when at least this many characters follow");

int main(int argc, char** argv) {
  absl::ParseCommandLine(argc, argv);
  mozc::zenz::ZenzModel::Options options;
  options.n_threads = absl::GetFlag(FLAGS_threads);
  auto model =
      mozc::zenz::ZenzModel::Create(absl::GetFlag(FLAGS_model), options);
  if (!model.ok()) return 1;
  std::string line;
  while (std::getline(std::cin, line)) {
    std::vector<std::string> f = absl::StrSplit(line, '\t');
    if (f.size() < 3) continue;
    const std::string& left = f[1];
    const std::string& reading = f[2];
    auto t0 = std::chrono::steady_clock::now();
    const std::string whole = (*model)->ConvertGreedy(left, "", reading).value;
    auto t1 = std::chrono::steady_clock::now();
    // Pieces.
    std::vector<std::string> pieces;
    std::string cur;
    int n = 0;
    size_t total = 0;
    for (absl::string_view c : mozc::Utf8AsChars(reading)) total += !c.empty();
    size_t pos = 0;
    for (absl::string_view c : mozc::Utf8AsChars(reading)) {
      cur += c;
      ++n;
      ++pos;
      const bool end = c == "。" || c == "．" || c == "！" || c == "？";
      const bool comma = c == "、" || c == "，";
      const bool punct =
          end || (comma && !absl::GetFlag(FLAGS_sentence_end_only) &&
                  total - pos >=
                      static_cast<size_t>(absl::GetFlag(FLAGS_min_tail)));
      if (punct || (absl::GetFlag(FLAGS_max_piece) > 0 &&
                    n >= absl::GetFlag(FLAGS_max_piece))) {
        pieces.push_back(cur);
        cur.clear();
        n = 0;
      }
    }
    if (!cur.empty()) pieces.push_back(cur);
    std::string out, ctx = left;
    double last_ms = 0;
    for (const std::string& p : pieces) {
      auto a = std::chrono::steady_clock::now();
      const std::string v = (*model)->ConvertGreedy(ctx, "", p).value;
      last_ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - a)
                    .count();
      out += v;
      ctx += v;
    }
    std::cout << f[0] << "\t" << whole << "\t" << out << "\t"
              << std::chrono::duration<double, std::milli>(t1 - t0).count()
              << "\t" << last_ms << "\n";
  }
  return 0;
}
