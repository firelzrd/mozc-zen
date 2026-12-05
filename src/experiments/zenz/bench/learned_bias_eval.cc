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

// Evaluation of ZenzModel's learned bias (zenz/learned_bias.h,
// docs/design_doc/zenz_learning.md §8): converts each case with greedy
// decoding and a beam search and prints the outputs with their scores.
//
//   learned_bias_eval MODEL CASES ENTRIES [--bias=MODE] [--beam=5]
//       [--threads=N] [--no-beam] [--keystrokes] [--gpu] [--segments=FILE]
//
// MODE: "entries" (default): each case with the entries that apply to it
// (SetLearnedBias per case); "none": no bias set ever; "empty": an empty
// bias set once; "nomatch": a bias set once whose entries no case has.
// none, empty and nomatch make the same calls, so their outputs must be
// identical to the last bit (§0); none is all an older ZenzModel can do
// (built with -DLEARNED_BIAS_EVAL_NONE_ONLY, ENTRIES is then not read).
//
// CASES rows: id, left context, reading (hiragana or katakana), ...
// ENTRIES rows: scope ("*" for every case, else a case id), reading,
// original (empty for a dictionary word), surface, kind (name, dict, orth,
// homo), triggered (1: only where zenz writes the original, 0: anywhere),
// then contexts as ctx=LEFT|LEFT2|RIGHT[|COUNT] and "forced" (LearnedEntry::forced:
// a user dictionary word of high priority); rows starting with "#" are
// skipped.
// Output rows: id, mode, g (greedy) or b<k> (beam k), value, score (the
// greedy one: its character probabilities, the beam's: its log prob).
// --gpu is the product's GPU acceleration (ZenzModel::Options::gpu: the
// Vulkan backend next to libllama, with build.sh's run-time loaded
// backends; else the CPU). Outputs of the CPU and the GPU differ in
// rounding: compare runs on the same backend.
// --segments: Mozc's conversion of each case, where user dictionary words
// (entries without an original) apply (zenz::MozcSegment; rows: id, start
// in characters, content key); without it, or for a case it has no row
// for, they do not apply (as without a conversion).
// --keystrokes also types each reading a character at a time (as
// zenz_model_bench) and prints the median greedy time per keystroke.
//
// learned_bias/ has the cases (ctx_cases.tsv) and the scripts that make
// the inputs and score the outputs (ctxeval.py); they work in $LB_WORK
// (this program built there as "lbe" with build.sh, MAIN=this file).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "base/util.h"
#include "zenz/zenz_model.h"
#ifndef LEARNED_BIAS_EVAL_NONE_ONLY
#include "zenz/learned_bias.h"
#endif  // LEARNED_BIAS_EVAL_NONE_ONLY

namespace {

std::vector<std::string> Split(const std::string& line, char sep) {
  std::vector<std::string> out;
  std::istringstream ss(line);
  std::string f;
  while (std::getline(ss, f, sep)) out.push_back(f);
  if (!line.empty() && line.back() == sep) out.push_back("");
  return out;
}

double Median(std::vector<double> v) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

#ifndef LEARNED_BIAS_EVAL_NONE_ONLY
using mozc::zenz::LearnedBias;
using mozc::zenz::LearnedContext;
using mozc::zenz::LearnedEntry;
using mozc::zenz::LearnedKind;

bool ParseKind(const std::string& s, LearnedKind* kind) {
  if (s == "name") *kind = LearnedKind::kName;
  else if (s == "dict") *kind = LearnedKind::kDictionary;
  else if (s == "orth") *kind = LearnedKind::kOrthographic;
  else if (s == "homo") *kind = LearnedKind::kHomophone;
  else return false;
  return true;
}

std::map<std::string, std::vector<LearnedEntry>> ReadEntries(
    const char* path) {
  std::map<std::string, std::vector<LearnedEntry>> scoped;
  std::ifstream f(path);
  std::string line;
  while (std::getline(f, line)) {
    const std::vector<std::string> c = Split(line, '\t');
    if (c.size() < 6 || c[0].empty() || c[0][0] == '#') continue;
    LearnedEntry e;
    e.reading = c[1];
    e.original = c[2];
    e.surface = c[3];
    if (!ParseKind(c[4], &e.kind)) {
      std::fprintf(stderr, "unknown kind: %s\n", line.c_str());
      std::exit(2);
    }
    e.triggered = c[5] == "1";
    for (size_t i = 6; i < c.size(); ++i) {
      if (c[i] == "forced") e.forced = true;
      if (c[i].rfind("ctx=", 0) != 0) continue;
      const std::vector<std::string> p = Split(c[i].substr(4), '|');
      LearnedContext ctx;
      if (p.size() > 0) ctx.left = p[0];
      if (p.size() > 1) ctx.left2 = p[1];
      if (p.size() > 2) ctx.right = p[2];
      if (p.size() > 3) ctx.count = std::max(1, std::atoi(p[3].c_str()));
#ifndef CTX_OLD
      if (ctx.right == "$END") {
        ctx.right.clear();
        ctx.right_end = true;
      }
#endif
      e.contexts.push_back(std::move(ctx));
    }
    scoped[c[0]].push_back(std::move(e));
  }
  return scoped;
}
#endif  // LEARNED_BIAS_EVAL_NONE_ONLY

}  // namespace

int main(int argc, char** argv) {
  if (argc < 4) {
    std::fprintf(stderr, "usage: %s MODEL CASES ENTRIES [options]\n", argv[0]);
    return 2;
  }
  std::string mode = "entries";
  int beam = 5, threads = 8;
  bool do_beam = true, keystrokes = false, gpu = false;
  std::string segments_path;
#ifndef CTX_OLD
  mozc::zenz::ConflictScoring cs;
#endif
  for (int i = 4; i < argc; ++i) {
    const std::string a = argv[i];
    auto val = [&](const char* p) { return a.substr(std::string(p).size()); };
    if (a.rfind("--bias=", 0) == 0) {
      mode = val("--bias=");
    } else if (a.rfind("--beam=", 0) == 0) {
      beam = std::atoi(val("--beam=").c_str());
    } else if (a.rfind("--threads=", 0) == 0) {
      threads = std::atoi(val("--threads=").c_str());
    } else if (a.rfind("--wr=", 0) == 0) {
#ifndef CTX_OLD
      cs.right_weight = std::atof(val("--wr=").c_str());
#endif
    } else if (a.rfind("--wl=", 0) == 0) {
#ifndef CTX_OLD
      cs.left_weight = std::atof(val("--wl=").c_str());
#endif
    } else if (a == "--no-beam") {
      do_beam = false;
    } else if (a == "--gpu") {
      gpu = true;
    } else if (a.rfind("--segments=", 0) == 0) {
      segments_path = val("--segments=");
    } else if (a == "--keystrokes") {
      keystrokes = true;
    } else {
      std::fprintf(stderr, "unknown option: %s\n", a.c_str());
      return 2;
    }
  }
#ifndef CTX_OLD
  mozc::zenz::SetConflictScoring(cs);
#endif
#ifdef LEARNED_BIAS_EVAL_NONE_ONLY
  if (mode != "none") {
    std::fprintf(stderr, "built for --bias=none only\n");
    return 2;
  }
#else   // LEARNED_BIAS_EVAL_NONE_ONLY
  if (mode != "none" && mode != "empty" && mode != "nomatch" &&
      mode != "entries") {
    std::fprintf(stderr, "unknown --bias=%s\n", mode.c_str());
    return 2;
  }
#endif  // LEARNED_BIAS_EVAL_NONE_ONLY

  struct Case {
    std::string id, left, reading;
  };
  std::vector<Case> cases;
  {
    std::ifstream f(argv[2]);
    std::string line;
    while (std::getline(f, line)) {
      const std::vector<std::string> c = Split(line, '\t');
      if (c.size() >= 3 && !c[2].empty()) cases.push_back({c[0], c[1], c[2]});
    }
  }

#ifndef LEARNED_BIAS_EVAL_NONE_ONLY
  std::map<std::string, std::vector<mozc::zenz::MozcSegment>> segments;
  if (!segments_path.empty()) {
    std::ifstream f(segments_path);
    std::string line;
    while (std::getline(f, line)) {
      const std::vector<std::string> c = Split(line, '\t');
      if (c.size() < 3) continue;
      segments[c[0]].push_back(
          {static_cast<size_t>(std::atoi(c[1].c_str())), c[2]});
    }
  }
#endif  // LEARNED_BIAS_EVAL_NONE_ONLY

  mozc::zenz::ZenzModel::Options opt;
  opt.n_threads = threads;
  opt.gpu = gpu;
  auto model = mozc::zenz::ZenzModel::Create(argv[1], opt);
  if (!model.ok()) {
    std::fprintf(stderr, "load failed\n");
    return 1;
  }
  mozc::zenz::ZenzModel& m = **model;

#ifndef LEARNED_BIAS_EVAL_NONE_ONLY
  std::map<std::string, std::vector<LearnedEntry>> scoped;
  if (mode == "entries") scoped = ReadEntries(argv[3]);
  if (mode == "empty") {
    m.SetLearnedBias(
        std::make_shared<const LearnedBias>(std::vector<LearnedEntry>{}));
  } else if (mode == "nomatch") {
    // A reading no case has (ゐ is not typed).
    LearnedEntry e;
    e.reading = "ゐゐゐ";
    e.surface = "井井井";
    e.kind = LearnedKind::kName;
    m.SetLearnedBias(
        std::make_shared<const LearnedBias>(std::vector<LearnedEntry>{e}));
  }
#endif  // LEARNED_BIAS_EVAL_NONE_ONLY

  std::vector<double> key_ms;
  for (const Case& c : cases) {
#ifndef LEARNED_BIAS_EVAL_NONE_ONLY
    if (mode == "entries") {
      std::vector<LearnedEntry> entries = scoped["*"];
      const auto own = scoped.find(c.id);
      if (own != scoped.end()) {
        entries.insert(entries.end(), own->second.begin(), own->second.end());
      }
      m.SetLearnedBias(std::make_shared<const LearnedBias>(std::move(entries)));
    }
#endif  // LEARNED_BIAS_EVAL_NONE_ONLY
    if (keystrokes) {
      const size_t n = mozc::Util::CharsLen(c.reading);
      for (size_t k = 1; k <= n; ++k) {
        const std::string prefix(mozc::Util::Utf8SubString(c.reading, 0, k));
        const auto t0 = std::chrono::steady_clock::now();
        m.ConvertGreedy(c.left, "", prefix);
        key_ms.push_back(std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - t0)
                             .count());
      }
    }
#ifndef LEARNED_BIAS_EVAL_NONE_ONLY
    const std::vector<mozc::zenz::MozcSegment>& segs = segments[c.id];
    const auto g = m.ConvertGreedy(c.left, "", c.reading, nullptr, segs);
#else   // LEARNED_BIAS_EVAL_NONE_ONLY
    const auto g = m.ConvertGreedy(c.left, "", c.reading);
#endif  // LEARNED_BIAS_EVAL_NONE_ONLY
    std::string probs;
    for (const double p : g.char_probs) {
      char buf[32];
      std::snprintf(buf, sizeof(buf), "%s%.17g", probs.empty() ? "" : ",", p);
      probs += buf;
    }
    std::printf("%s\t%s\tg\t%s\t%s\n", c.id.c_str(), mode.c_str(),
                g.value.c_str(), probs.c_str());
    if (do_beam) {
#ifndef LEARNED_BIAS_EVAL_NONE_ONLY
      const auto cands = m.Convert(c.left, "", c.reading, beam, segs);
#else   // LEARNED_BIAS_EVAL_NONE_ONLY
      const auto cands = m.Convert(c.left, "", c.reading, beam);
#endif  // LEARNED_BIAS_EVAL_NONE_ONLY
      for (size_t i = 0; i < cands.size(); ++i) {
        std::printf("%s\t%s\tb%zu\t%s\t%.17g\n", c.id.c_str(), mode.c_str(),
                    i, cands[i].value.c_str(), cands[i].log_prob);
      }
    }
    std::fflush(stdout);
  }
  if (!key_ms.empty()) {
    double mean = 0;
    for (const double x : key_ms) mean += x;
    std::fprintf(stderr, "keystroke %s: n=%zu median %.2f ms mean %.2f ms\n",
                 mode.c_str(), key_ms.size(), Median(key_ms),
                 mean / key_ms.size());
  }
  return 0;
}
