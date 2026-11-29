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

// Throwaway experiments for live segmented conversion.
//  A: latency of re-converting the whole input on every keystroke.
//  B: re-conversion that keeps user-fixed segments after appending input.
//  N: whole-sentence N-best and how often segmentations differ.
#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_join.h"
#include "base/init_mozc.h"
#include "converter/candidate.h"
#include "converter/immutable_converter.h"
#include "converter/inner_segment.h"
#include "converter/segments.h"
#include "data_manager/oss/oss_data_manager.h"
#include "engine/modules.h"
#include "request/options.h"

ABSL_FLAG(std::string, mode, "all", "a|b|n|all");

namespace mozc {
namespace {

using Clock = std::chrono::steady_clock;

std::string Join(const Segments& segs) {
  std::vector<std::string> v;
  for (const Segment& s : segs.conversion_segments()) {
    v.push_back(s.candidates_size() ? s.candidate(0).value : "<none>");
  }
  return absl::StrJoin(v, " | ");
}

std::vector<std::string> SplitChars(const std::string& s) {
  std::vector<std::string> out;
  for (size_t i = 0; i < s.size();) {
    unsigned char c = s[i];
    size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    out.push_back(s.substr(i, n));
    i += n;
  }
  return out;
}

void ExpA(const ImmutableConverter& ic) {
  const std::vector<std::string> sentences = {
      "わたしのなまえはなかのです",
      "きょうはてんきがいいのでさんぽにいこうとおもいます",
      "あしたのかいぎのしりょうはごぜんちゅうにおくっておいてもらえますか",
      "このぷろじぇくとではにゅーらるげんごもでるをつかったかなかんじへんかんの"
      "せいどをひょうかするためのきじゅんをつくります",
  };
  ConversionOptions opt;
  opt.request_type = RequestType::CONVERSION;
  for (const auto& s : sentences) {
    auto chars = SplitChars(s);
    std::string prefix;
    double total = 0, worst = 0;
    for (const auto& c : chars) {
      prefix += c;
      Segments segs;
      segs.InitForConvert(prefix);
      auto t0 = Clock::now();
      if (!ic.Convert(opt, &segs)) std::cerr << "fail " << prefix << "\n";
      double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0)
                      .count();
      total += ms;
      worst = std::max(worst, ms);
      if (prefix == s) {
        std::cout << "A len=" << chars.size() << " last=" << ms
                  << "ms avg=" << total / chars.size() << "ms worst=" << worst
                  << "ms\n  " << Join(segs) << "\n";
      }
    }
  }
}

// Fix segment `idx` to candidate `cand` (FIXED_VALUE), merge everything after
// it into one FREE segment, append `more`, and convert again.
void ExpB(const ImmutableConverter& ic, const std::string& first,
          const std::string& more, int idx, const std::string& want_value,
          bool boundary_only) {
  ConversionOptions opt;
  Segments segs;
  segs.InitForConvert(first);
  if (!ic.Convert(opt, &segs)) return;
  std::cout << "B before: " << Join(segs) << "\n";
  // Keep segments [0, idx]; find candidate with want_value in segment idx.
  Segment* target = segs.mutable_conversion_segment(idx);
  int found = -1;
  for (size_t i = 0; i < target->candidates_size(); ++i) {
    if (target->candidate(i).value == want_value) { found = i; break; }
  }
  if (found < 0) {
    std::cout << "  candidate " << want_value << " not found in segment "
              << target->key() << "\n";
    return;
  }
  target->move_candidate(found, 0);
  // Freeze the earlier segments with their current top candidate too.
  for (int i = 0; i <= idx; ++i) {
    segs.mutable_conversion_segment(i)->set_segment_type(
        boundary_only && i == idx ? Segment::FIXED_BOUNDARY
                                  : Segment::FIXED_VALUE);
  }
  std::string rest;
  for (size_t i = idx + 1; i < segs.conversion_segments_size(); ++i) {
    rest += segs.conversion_segment(i).key();
  }
  segs.erase_segments(segs.history_segments_size() + idx + 1,
                      segs.conversion_segments_size() - idx - 1);
  Segment* tail = segs.add_segment();
  tail->set_key(rest + more);
  tail->set_segment_type(Segment::FREE);
  auto t0 = Clock::now();
  bool ok = ic.Convert(opt, &segs);
  double ms =
      std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
  std::cout << "  fix seg" << idx << "=" << want_value
            << (boundary_only ? " (boundary only)" : "") << ", append '" << more
            << "' -> " << (ok ? Join(segs) : "<convert failed>") << "  ("
            << ms << "ms)\n";
  // Also show what a plain conversion of the whole key gives.
  Segments plain;
  plain.InitForConvert(first + more);
  if (ic.Convert(opt, &plain)) std::cout << "  plain: " << Join(plain) << "\n";
}

// Segments given explicitly: (key, FIXED_BOUNDARY?) list, last is FREE.
void ExpR(const ImmutableConverter& ic,
          const std::vector<std::pair<std::string, bool>>& parts) {
  ConversionOptions opt;
  Segments segs;
  for (const auto& [k, fixed] : parts) {
    Segment* s = segs.add_segment();
    s->set_key(k);
    s->set_segment_type(fixed ? Segment::FIXED_BOUNDARY : Segment::FREE);
  }
  bool ok = ic.Convert(opt, &segs);
  std::string desc;
  for (const auto& [k, fixed] : parts) desc += k + (fixed ? "[fixed] " : " ");
  std::cout << "R " << desc << "-> " << (ok ? Join(segs) : "<fail>") << "\n";
  if (ok && segs.conversion_segments_size() > 0) {
    std::cout << "  seg0 cands:";
    const Segment& s0 = segs.conversion_segment(0);
    for (size_t i = 0; i < std::min<size_t>(5, s0.candidates_size()); ++i)
      std::cout << " " << s0.candidate(i).value;
    std::cout << "\n";
  }
}

void ExpN(const ImmutableConverter& ic, const std::string& key) {
  ConversionOptions opt;
  opt.request_type = RequestType::PREDICTION;
  opt.max_dictionary_prediction_candidates_size = 20;
  Segments segs;
  segs.InitForConvert(key);
  auto t0 = Clock::now();
  if (!ic.Convert(opt, &segs)) { std::cout << "N fail\n"; return; }
  double ms =
      std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
  const Segment& s = segs.conversion_segment(0);
  std::cout << "N " << key << " (" << ms << "ms, " << s.candidates_size()
            << " cands)\n";
  for (size_t i = 0; i < s.candidates_size(); ++i) {
    const auto& c = s.candidate(i);
    if (c.key != key) continue;  // whole-key candidates only
    std::vector<std::string> parts;
    for (const auto& it : c.inner_segments()) {
      parts.emplace_back(it.GetValue());
    }
    std::cout << "  " << i << ": " << absl::StrJoin(parts, " | ")
              << "  cost=" << c.cost << "\n";
  }
}

// stdin: context \t hiragana ; stdout: context \t hiragana \t c1|c2|...
// c1 is the normal (multi-segment) conversion result, then unique
// whole-key realtime candidates in Mozc's order.
void ExpTsv(const ImmutableConverter& ic, int k) {
  std::string line;
  while (std::getline(std::cin, line)) {
    size_t tab = line.find('\t');
    std::string ctx = tab == std::string::npos ? "" : line.substr(0, tab);
    std::string key = tab == std::string::npos ? line : line.substr(tab + 1);
    std::vector<std::string> out;
    auto add = [&](const std::string& v) {
      if (std::find(out.begin(), out.end(), v) == out.end() &&
          (int)out.size() < k)
        out.push_back(v);
    };
    {
      ConversionOptions opt;
      Segments segs;
      segs.InitForConvert(key);
      if (ic.Convert(opt, &segs)) {
        std::string v;
        for (const Segment& sg : segs.conversion_segments())
          v += sg.candidate(0).value;
        add(v);
      }
    }
    ConversionOptions opt;
    opt.request_type = RequestType::PREDICTION;
    Segments segs;
    segs.InitForConvert(key);
    if (ic.Convert(opt, &segs)) {
      const Segment& sg = segs.conversion_segment(0);
      for (size_t i = 0; i < sg.candidates_size(); ++i)
        if (sg.candidate(i).key == key) add(sg.candidate(i).value);
    }
    std::cout << ctx << "\t" << key << "\t" << absl::StrJoin(out, "|")
              << "\n";
  }
}

int Run(int argc, char** argv) {
  InitMozc(argv[0], &argc, &argv);
  auto modules =
      engine::Modules::Create(std::make_unique<const oss::OssDataManager>());
  if (!modules.ok()) { std::cerr << "modules\n"; return 1; }
  ImmutableConverter ic(**modules);
  const std::string mode = absl::GetFlag(FLAGS_mode);
  if (mode == "tsv") { ExpTsv(ic, 15); return 0; }
  if (mode == "seg") {
    // stdin: hiragana per line; stdout: segment keys joined by '|'
    std::string line;
    while (std::getline(std::cin, line)) {
      ConversionOptions opt;
      Segments segs;
      segs.InitForConvert(line);
      std::vector<std::string> keys;
      if (ic.Convert(opt, &segs))
        for (const Segment& sg : segs.conversion_segments()) keys.emplace_back(sg.key());
      std::cout << absl::StrJoin(keys, "|") << "\n";
    }
    return 0;
  }
  if (mode == "a" || mode == "all") ExpA(ic);
  if (mode == "b" || mode == "all") {
    ExpB(ic, "いれたてのおちゃ", "をのむ", 0, "入れた", false);
    ExpB(ic, "わたしのなまえは", "なかのです", 0, "渡しの", false);
    ExpB(ic, "きしゃのきしゃがきしゃで", "きしゃした", 1, "記者が", false);
    ExpB(ic, "きょうはいしゃに", "いきます", 0, "今日は", true);
  }
  if (mode == "r" || mode == "all") {
    ExpR(ic, {{"いれた", true}, {"てのおちゃ", false}});
    ExpR(ic, {{"いれた", true}, {"てのおちゃをのむ", false}});
  }
  if (mode == "n" || mode == "all") {
    ExpN(ic, "いれたてのおちゃ");
    ExpN(ic, "きょうはいしゃにいく");
    ExpN(ic, "ここではきものをぬぐ");
    ExpN(ic, "きしゃのきしゃがきしゃできしゃした");
  }
  return 0;
}

}  // namespace
}  // namespace mozc

int main(int argc, char** argv) { return mozc::Run(argc, argv); }
