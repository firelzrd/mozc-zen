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

// Scores given conversions: for each "left context<TAB>reading<TAB>value
// <TAB>value..." line, prints the greedy conversion and the log probability
// of it and of each value (ZenzModel::Score).
//   score_main --model=zenz.gguf < cases.tsv

#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/strings/str_split.h"
#include "zenz/zenz_model.h"

ABSL_FLAG(std::string, model, "", "zenz GGUF model");
ABSL_FLAG(int, threads, 4, "threads");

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
  std::cout << std::fixed << std::setprecision(2);
  while (std::getline(std::cin, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = absl::StrSplit(line, '\t');
    if (f.size() < 2) continue;
    const std::string& left = f[0];
    const std::string& reading = f[1];
    const std::string greedy = (*model)->ConvertGreedy(left, "", reading).value;
    std::cout << (left.empty() ? "" : left + " | ") << reading << "\n  greedy "
              << greedy << " " << (*model)->Score(left, "", reading, greedy)
              << "\n";
    for (size_t i = 2; i < f.size(); ++i) {
      std::cout << "  " << f[i] << " " << (*model)->Score(left, "", reading, f[i])
                << "\n";
    }
  }
  return 0;
}
