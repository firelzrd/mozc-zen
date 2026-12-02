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

// Latency of the product's ZenzModel (zenz/zenz_model.cc, compiled as is)
// on whatever llama.cpp it is linked against (CPU-only or Vulkan): typing
// (ConvertGreedy per character, with left context) and Space (beam search).
//
//   zenz_model_bench MODEL TSV [--threads=N] [--items=N] [--beam=N]
//                    [--passes=N] [--out=FILE] [--gpu] [--fixed-threads]
//
// Each pass runs all items; statistics are printed per pass (the first pass
// includes llama.cpp's lazy GPU pipeline creation), outputs of the last pass
// go to FILE.
// TSV rows: left context, reading (katakana), ... (tools/ajimee.tsv).
// --fixed-threads keeps N threads under load (the product scales them to
// the free CPUs: zenz/cpu_load.h).
// --gpu is the product's GPU acceleration: with run-time loaded backends
// (build.sh), the Vulkan backend next to libllama is loaded and the model
// runs on its GPU; a static llama.cpp runs on the CPU only.
// $MOZC_ZENZ_NPU (the NPU engines' directory) turns on the product's NPU
// acceleration with that directory.

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "base/util.h"
#include "zenz/zenz_model.h"

namespace {

using Clock = std::chrono::steady_clock;

double Ms(Clock::time_point a, Clock::time_point b) {
  return std::chrono::duration<double, std::milli>(b - a).count();
}

double CpuSec() {
  rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec + ru.ru_stime.tv_sec +
         (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
}

long long ReadSys(const char* path) {
  std::ifstream f(path);
  long long v = -1;
  f >> v;
  return v;
}

long long GpuMem() {
  return ReadSys("/sys/class/drm/card0/device/mem_info_vram_used") +
         ReadSys("/sys/class/drm/card0/device/mem_info_gtt_used");
}

struct Stats {
  std::vector<double> v;
  void Add(double x) { v.push_back(x); }
  double Q(double q) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, static_cast<size_t>(q * v.size()))];
  }
  double Mean() const {
    double s = 0;
    for (double x : v) s += x;
    return v.empty() ? 0 : s / v.size();
  }
  void Print(const char* name) {
    std::printf("%-22s n=%5zu  median %7.2f  p90 %7.2f  p99 %7.2f  mean %7.2f  max %7.2f ms\n",
                name, v.size(), Q(0.5), Q(0.9), Q(0.99), Mean(), Q(1.0));
  }
};

std::string FirstChars(const std::string& s, size_t n) {
  return std::string(mozc::Util::Utf8SubString(s, 0, n));
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s MODEL TSV [--threads=N] [--items=N] [--beam=N] [--out=FILE] [--gpu]\n", argv[0]);
    return 2;
  }
  const std::string model_path = argv[1];
  int threads = 4, items = 1000, beam = 5, passes = 1;
  bool gpu = false, fixed_threads = false;
  std::string out_path;
  for (int i = 3; i < argc; ++i) {
    const std::string a = argv[i];
    if (a.rfind("--threads=", 0) == 0) threads = std::atoi(a.c_str() + 10);
    else if (a.rfind("--items=", 0) == 0) items = std::atoi(a.c_str() + 8);
    else if (a.rfind("--beam=", 0) == 0) beam = std::atoi(a.c_str() + 7);
    else if (a.rfind("--passes=", 0) == 0) passes = std::atoi(a.c_str() + 9);
    else if (a.rfind("--out=", 0) == 0) out_path = a.substr(6);
    else if (a == "--gpu") gpu = true;
    else if (a == "--fixed-threads") fixed_threads = true;
  }
  struct Row { std::string left, reading; };
  std::vector<Row> rows;
  {
    std::ifstream f(argv[2]);
    std::string line;
    while (std::getline(f, line) && static_cast<int>(rows.size()) < items) {
      std::istringstream ss(line);
      Row r;
      std::getline(ss, r.left, '\t');
      std::getline(ss, r.reading, '\t');
      if (!r.reading.empty()) rows.push_back(r);
    }
  }

  const long long mem0 = GpuMem();
  const double cpu0 = CpuSec();
  const auto t0 = Clock::now();
  mozc::zenz::ZenzModel::Options opt;
  opt.n_threads = threads;
  opt.gpu = gpu;
  opt.adapt_threads = !fixed_threads;
  if (const char* npu = std::getenv("MOZC_ZENZ_NPU"); npu && *npu) {
    opt.npu = true;
    opt.npu_root = npu;
  }
  auto model = mozc::zenz::ZenzModel::Create(model_path, opt);
  const auto t1 = Clock::now();
  if (!model.ok()) {
    std::fprintf(stderr, "load failed: %s\n", model.status().message().c_str());
    return 1;
  }
  mozc::zenz::ZenzModel& m = **model;
  const long long mem1 = GpuMem();
  // First conversion (pipeline creation / warm-up), then a second one.
  const auto t2 = Clock::now();
  m.ConvertGreedy("", "", "テスト");
  const auto t3 = Clock::now();
  m.Convert("", "", "ニカイメ", beam);
  const auto t4 = Clock::now();
  m.ConvertGreedy("", "", "ニカイメノヘンカン");
  const auto t5 = Clock::now();
  const long long mem2 = GpuMem();
  std::printf("load %.1f ms, first greedy %.1f ms, first beam %.1f ms, next greedy %.1f ms\n",
              Ms(t0, t1), Ms(t2, t3), Ms(t3, t4), Ms(t4, t5));
  std::printf("gpu mem (vram+gtt, system-wide) delta: after load %+.1f MiB, after warm-up %+.1f MiB\n",
              (mem1 - mem0) / 1048576.0, (mem2 - mem0) / 1048576.0);

  for (int pass = 1; pass <= passes; ++pass) {
  std::ofstream out;
  if (!out_path.empty() && pass == passes) out.open(out_path);
  Stats key, key_first, key_rest, space;
  double cpu_key = 0, wall_key = 0, cpu_space = 0, wall_space = 0;
  for (size_t r = 0; r < rows.size(); ++r) {
    const Row& row = rows[r];
    const size_t n = mozc::Util::CharsLen(row.reading);
    std::string last;
    for (size_t k = 1; k <= n; ++k) {
      const std::string prefix = FirstChars(row.reading, k);
      const double c0 = CpuSec();
      const auto a = Clock::now();
      const auto g = m.ConvertGreedy(row.left, "", prefix);
      const auto b = Clock::now();
      cpu_key += CpuSec() - c0;
      wall_key += Ms(a, b);
      key.Add(Ms(a, b));
      (k == 1 ? key_first : key_rest).Add(Ms(a, b));
      last = g.value;
      if (out.is_open()) out << r << "\tg" << k << "\t" << g.value << "\n";
    }
    const double c0 = CpuSec();
    const auto a = Clock::now();
    const auto cands = m.Convert(row.left, "", row.reading, beam);
    const auto b = Clock::now();
    cpu_space += CpuSec() - c0;
    wall_space += Ms(a, b);
    space.Add(Ms(a, b));
    if (out.is_open()) {
      for (size_t i = 0; i < cands.size(); ++i) {
        char lp[32];
        std::snprintf(lp, sizeof(lp), "%.4f", cands[i].log_prob);
        out << r << "\tb" << i << "\t" << cands[i].value << "\t" << lp << "\n";
      }
    }
  }
  std::printf("-- pass %d: items %zu, threads %d, beam %d\n", pass, rows.size(), threads, beam);
  key.Print("keystroke (all)");
  key_first.Print("keystroke (1st char)");
  key_rest.Print("keystroke (later)");
  space.Print("space (beam)");
  std::printf("cpu use: keystrokes %.2f cores, space %.2f cores (cpu time / wall time)\n",
              wall_key > 0 ? cpu_key * 1000 / wall_key : 0,
              wall_space > 0 ? cpu_space * 1000 / wall_space : 0);
  std::printf("pass wall: keystrokes %.1f s, space %.1f s\n", wall_key / 1000, wall_space / 1000);
  }
  std::printf("total cpu %.1f s\n", CpuSec() - cpu0);
  return 0;
}
