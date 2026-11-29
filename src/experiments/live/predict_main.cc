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


// Next-phrase prediction check: for each "left context<TAB>reading" line,
// predicts how the reading goes on (ZenzModel::PredictReading) and converts
// the predicted part.
//   predict_main --model=zenz.gguf < cases.tsv

#include <chrono>
#include <iostream>
#include <string>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "zenz/zenz_model.h"

ABSL_FLAG(std::string, model, "", "zenz GGUF model");
ABSL_FLAG(int, threads, 4, "threads");
ABSL_FLAG(int, max_chars, 16, "longest prediction");

int main(int argc, char** argv) {
  absl::ParseCommandLine(argc, argv);
  mozc::zenz::ZenzModel::Options options;
  options.n_threads = absl::GetFlag(FLAGS_threads);
  auto model =
      mozc::zenz::ZenzModel::Create(absl::GetFlag(FLAGS_model), options);
  if (!model.ok()) {
    std::cerr << model.status() << "\n";
    return 1;
  }
  std::string line;
  while (std::getline(std::cin, line)) {
    const size_t tab = line.find('\t');
    const std::string left = line.substr(0, tab);
    const std::string reading =
        tab == std::string::npos ? "" : line.substr(tab + 1);
    const auto t0 = std::chrono::steady_clock::now();
    const auto p = (*model)->PredictReading(left, reading,
                                            absl::GetFlag(FLAGS_max_chars));
    const auto t1 = std::chrono::steady_clock::now();
    const auto conv = (*model)->ConvertGreedy(left, "", reading + p.reading);
    const auto t2 = std::chrono::steady_clock::now();
    auto ms = [](auto a, auto b) {
      return std::chrono::duration_cast<std::chrono::milliseconds>(b - a)
          .count();
    };
    std::cout << left << " | " << reading << " -> +" << p.reading << " (p="
              << p.prob << ") => " << conv.value << "  [" << ms(t0, t1)
              << "+" << ms(t1, t2) << "ms]\n";
  }
  return 0;
}
