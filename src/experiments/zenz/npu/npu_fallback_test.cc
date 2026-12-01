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

// ZenzModel with the NPU engine: requests that do not fit in the engine's
// context run on the CPU (llama.cpp), and give exactly the CPU's results;
// the others run on the engine. With the fake engine (fake_npu.cc), whose
// results are recognizable.
//
//   npu_fallback_test MODEL.gguf FAKE_ENGINE_DIR
//   (FAKE_ENGINE_DIR: libzenz_npu.so built from fake_npu.cc, and a
//   meta.txt for the model's shape; build.sh makes both)

#include <dlfcn.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "zenz/zenz_model.h"

namespace {

using mozc::zenz::ZenzModel;

int failures = 0;

void Check(bool ok, const std::string& what) {
  std::printf("%s: %s\n", ok ? "ok" : "FAILED", what.c_str());
  if (!ok) ++failures;
}

void WriteMeta(const std::string& dir, int ctx) {
  std::ofstream f(dir + "/meta.txt");
  // xsmall's shape (weights_bytes: npu_pack's BlobBytes)
  f << "d 512\nlayers 6\nheads 8\nvocab 6000\nslots 7\nnb 4\n"
    << "weights_bytes 25030656\nfavoured 100\nctx " << ctx << "\n";
}

std::unique_ptr<ZenzModel> Load(const std::string& model, const std::string& npu_root) {
  ZenzModel::Options o;
  o.n_threads = 4;
  o.npu = !npu_root.empty();
  o.npu_root = npu_root;
  auto m = ZenzModel::Create(model, o);
  if (!m.ok()) {
    std::printf("cannot load %s\n", model.c_str());
    std::exit(1);
  }
  return *std::move(m);
}

struct Results {
  std::string greedy;
  std::vector<std::string> beam;
  std::string predicted;
  std::vector<double> scores;
  bool operator==(const Results&) const = default;
};

// Every request kind on a long input (left context and reading).
Results Run(ZenzModel& m, const std::string& left, const std::string& reading) {
  Results r;
  r.greedy = m.ConvertGreedy(left, "", reading).value;
  for (const auto& c : m.Convert(left, "", reading, 4)) r.beam.push_back(c.value);
  r.predicted = m.PredictReading(left, reading, 16).reading;
  const std::string values[] = {"天気がいい", "転機がいい"};
  r.scores = m.ScoreTails(left, "", reading, values);
  return r;
}

// The same on the CPU, each request on a model of its own (nothing
// cached: as a request moved to the CPU runs).
Results RunFresh(const std::string& model, const std::string& left,
                 const std::string& reading) {
  Results r;
  r.greedy = Load(model, "")->ConvertGreedy(left, "", reading).value;
  for (const auto& c : Load(model, "")->Convert(left, "", reading, 4)) {
    r.beam.push_back(c.value);
  }
  r.predicted = Load(model, "")->PredictReading(left, reading, 16).reading;
  const std::string values[] = {"天気がいい", "転機がいい"};
  r.scores = Load(model, "")->ScoreTails(left, "", reading, values);
  return r;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: %s MODEL.gguf FAKE_ENGINE_DIR\n", argv[0]);
    return 2;
  }
  const std::string model = argv[1], dir = argv[2];
  void* lib = dlopen((dir + "/libzenz_npu.so").c_str(), RTLD_NOW);
  auto evals = reinterpret_cast<int (*)()>(lib ? dlsym(lib, "fake_npu_evals") : nullptr);
  if (!evals) {
    std::printf("no fake engine in %s\n", dir.c_str());
    return 1;
  }
  const std::string left = "きょうはとてもいい日です。散歩に行きたいと思います。";
  const std::string reading = "てんきがいいのでこうえんまであるいていこうとおもいます";

  const Results want = RunFresh(model, left, reading);
  Check(!want.greedy.empty() && !want.beam.empty() && want.scores.size() == 2,
        "CPU results: " + want.greedy);

  // A context of 16 positions: nothing fits, everything runs on the CPU.
  WriteMeta(dir, 16);
  {
    auto m = Load(model, dir);
    const Results got = Run(*m, left, reading);
    Check(got.greedy == want.greedy, "greedy beyond the context = CPU");
    Check(got.beam == want.beam, "beam beyond the context = CPU");
    Check(got.predicted == want.predicted, "prediction beyond the context = CPU");
    Check(got.scores == want.scores, "scores beyond the context = CPU");
    // Again (the engine still used for what fits: nothing here).
    Check(Run(*m, left, reading) == want, "the same again");
    // No speculation beyond the context (and none on the CPU).
    const int before = evals();
    Check(!m->SpeculateConvert(left, "", reading, 4), "no speculation beyond the context");
    Check(evals() == before, "speculation did not run on the engine");
  }

  // 256 positions: everything fits, the engine answers.
  WriteMeta(dir, 256);
  {
    auto m = Load(model, dir);
    const int before = evals();
    const Results got = Run(*m, left, reading);
    Check(evals() > before, "the engine runs what fits");
    Check(got.greedy != want.greedy, "its (fake) greedy result is the engine's");
    // speculation, then Space for the same input: the search kept
    Check(m->SpeculateConvert(left, "", reading + "ね", 4), "speculation finishes");
    const int after = evals();
    const auto beam = m->Convert(left, "", reading + "ね", 4);
    Check(evals() == after, "Space after a finished speculation decodes nothing");
  }
  // A context that the prompt fits but a long output would not: the
  // greedy decode overflows midway and runs again on the CPU.
  WriteMeta(dir, 60);
  {
    auto m = Load(model, dir);
    const std::string greedy = m->ConvertGreedy(left, "", reading).value;
    Check(greedy == want.greedy, "greedy overflowing midway = CPU");
  }
  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}
