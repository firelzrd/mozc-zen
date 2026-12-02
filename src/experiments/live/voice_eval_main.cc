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


// Evaluations of the voice segments (docs/design_doc/voice_segments.md §9)
// with Mozc's OSS data set, in a temporary profile.
//
//   voice_eval_main --mode=probe < texts
//     Each line's pieces (①) and blocks without words (③).
//   voice_eval_main --mode=align < cases
//     §9 2: each case (id \t reading in katakana \t surface; AJIMEE-Bench as
//     python3 -c 'import json,sys; [print(d["index"], d["input"],
//     d["expected_output"][0], sep="\t") for d in json.load(open(sys.argv[1]))]'
//     ajimee.json) taken as a voice result: the blocks show the surface as
//     it is (V2, and V1-V3), how many of the phrases have the reading the
//     case has (a baseline, with the phrases that do not, --details), and how
//     many characters are opaque.
//     (§9 3, the dictionary cases, is engine/voice_dict_cases_test.cc.)
//     TODO: §9 4, the first 300 of JSUT basic5000 recognized by
//     ReazonSpeech (experiments/asr), kept as test data and run as --mode=
//     align runs (shown as recognized, V1-V3), is not done yet: it needs the
//     recordings, which are not here.
//   voice_eval_main --mode=latency < texts
//     §8: ①-③ for 120 characters at a time of the texts (one after another),
//     with --words generated words in the user dictionary: p50 / p95 / max.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "base/file/temp_dir.h"
#include "base/strings/japanese.h"
#include "base/system_util.h"
#include "base/util.h"
#include "converter/converter_interface.h"
#include "data_manager/oss/oss_data_manager.h"
#include "engine/engine.h"
#include "engine/modules.h"
#include "engine/voice_segmenter.h"
#include "live/voice_segments.h"
#include "protocol/user_dictionary_storage.pb.h"

ABSL_FLAG(std::string, mode, "probe", "probe, align or latency");
ABSL_FLAG(bool, details, false,
          "align: print the phrases read otherwise; probe: the phrases");
ABSL_FLAG(int, words, 10000, "latency: words in the user dictionary");
ABSL_FLAG(int, runs, 20, "latency: runs of each text");
ABSL_FLAG(int, chars, 120, "latency: characters of each text");

namespace mozc {
namespace {

using live::VoicePiece;
using live::VoiceSegment;

std::string ShowPieces(const live::AlignedText& aligned) {
  std::string out;
  for (const VoicePiece& p : aligned.pieces) {
    if (!out.empty()) out += " ";
    if (p.phrase_start) out += "|";
    out += p.role == VoicePiece::Role::kContent    ? "C:"
           : p.role == VoicePiece::Role::kFunction ? "F:"
                                                   : "O:";
    absl::StrAppend(&out, p.surface, "/", p.reading);
  }
  return out;
}

std::string ShowSegments(const std::vector<VoiceSegment>& segments) {
  std::string out;
  for (const VoiceSegment& s : segments) {
    if (!out.empty()) out += " ";
    switch (s.kind) {
      case VoiceSegment::Kind::kAsr:
        absl::StrAppend(&out, s.surface, "/", s.reading);
        break;
      case VoiceSegment::Kind::kWord:
        absl::StrAppend(&out, "[", s.surface, "/", s.reading, "<", s.asr,
                        s.word_priority == live::WordPriority::kHigh ? "!"
                                                                     : "",
                        "]");
        break;
      case VoiceSegment::Kind::kOpaque:
        absl::StrAppend(&out, "(", s.surface, ")");
        break;
    }
  }
  return out;
}

class NoWords : public live::UserWordLookup {
 public:
  std::vector<live::UserWord> LookupPrefix(const std::string&) const override {
    return {};
  }
};

// Which characters of `a` the longest common subsequence with `b` takes.
std::vector<bool> Common(const std::vector<std::string>& a,
                         const std::vector<std::string>& b) {
  std::vector<std::vector<int>> dp(a.size() + 1,
                                   std::vector<int>(b.size() + 1, 0));
  for (size_t i = a.size(); i-- > 0;) {
    for (size_t j = b.size(); j-- > 0;) {
      dp[i][j] = a[i] == b[j] ? dp[i + 1][j + 1] + 1
                              : std::max(dp[i + 1][j], dp[i][j + 1]);
    }
  }
  std::vector<bool> taken(a.size(), false);
  size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    if (a[i] == b[j]) {
      taken[i++] = true;
      ++j;
    } else if (dp[i + 1][j] >= dp[i][j + 1]) {
      ++i;
    } else {
      ++j;
    }
  }
  return taken;
}

int Align(const ConverterInterface& converter) {
  const live::ReverseConversion reverse = [&](const std::string& text) {
    return engine::ReversePhrases(converter, text);
  };
  const NoWords words;
  size_t cases = 0, kept = 0, rules = 0, phrases = 0, read = 0, same = 0;
  size_t chars = 0, opaque = 0;
  std::string line;
  while (std::getline(std::cin, line)) {
    const std::vector<std::string> f = absl::StrSplit(line, '\t');
    if (f.size() < 3 || f[2].empty()) continue;
    const std::string& text = f[2];
    const std::string answer = japanese::KatakanaToHiragana(f[1]);
    const live::AlignedText aligned = live::AlignReverse(text, reverse);
    const std::vector<VoiceSegment> segments =
        live::SegmentVoice(aligned, live::MatchUserWords(aligned, words));
    ++cases;
    std::string shown;
    for (const VoiceSegment& s : segments) shown += s.surface;
    if (shown == text) ++kept;
    if (live::CheckVoiceSegments(text, aligned, segments, words).empty()) {
      ++rules;
    }
    if (aligned.reading == answer) ++same;
    // A phrase is read as the case reads it where all its characters are
    // in the common subsequence of the readings.
    const std::vector<bool> common =
        Common(Util::SplitStringToUtf8Chars(aligned.reading),
               Util::SplitStringToUtf8Chars(answer));
    size_t pos = 0;
    for (size_t i = 0; i < aligned.pieces.size();) {
      size_t end = i + 1;
      while (end < aligned.pieces.size() &&
             !aligned.pieces[end].phrase_start) {
        ++end;
      }
      std::string surface, reading;
      for (size_t k = i; k < end; ++k) {
        surface += aligned.pieces[k].surface;
        reading += aligned.pieces[k].reading;
        const size_t length = Util::CharsLen(aligned.pieces[k].surface);
        chars += length;
        if (aligned.pieces[k].role == VoicePiece::Role::kOpaque) {
          opaque += length;
        }
      }
      const size_t length = Util::CharsLen(reading);
      bool ok = true;
      for (size_t k = pos; k < pos + length; ++k) ok = ok && common[k];
      ++phrases;
      if (ok) {
        ++read;
      } else if (absl::GetFlag(FLAGS_details)) {
        std::cout << f[0] << "\t" << surface << "\t" << reading << "\t"
                  << answer << "\n";
      }
      pos += length;
      i = end;
    }
  }
  auto percent = [](size_t a, size_t b) {
    return b == 0 ? 0.0 : 100.0 * static_cast<double>(a) / b;
  };
  std::printf("cases %zu: shown as recognized (V2) %zu, V1-V3 %zu\n", cases,
              kept, rules);
  std::printf("reading as the case reads it: %zu (%.1f%%)\n", same,
              percent(same, cases));
  std::printf("phrases %zu: read as the case reads them %zu (%.1f%%)\n",
              phrases, read, percent(read, phrases));
  std::printf("characters %zu: opaque %zu (%.2f%%)\n", chars, opaque,
              percent(opaque, chars));
  return kept == cases && rules == cases ? 0 : 1;
}

int Probe(const ConverterInterface& converter) {
  const live::ReverseConversion reverse = [&](const std::string& text) {
    return engine::ReversePhrases(converter, text);
  };
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.empty()) continue;
    const live::AlignedText aligned = live::AlignReverse(line, reverse);
    std::cout << line << "\n";
    if (absl::GetFlag(FLAGS_details)) {
      // The reverse conversion's phrases as they come.
      for (const live::ReversePhrase& p :
           reverse(line).value_or(std::vector<live::ReversePhrase>())) {
        std::cout << "  " << p.surface << " " << p.reading << " ("
                  << p.content_surface << " " << p.content_reading << ")\n";
      }
    }
    std::cout << "  " << ShowPieces(aligned) << "\n  "
              << ShowSegments(live::SegmentVoice(aligned, {})) << "\n";
  }
  return 0;
}

// Words of 2 to 6 hiragana (some of them real readings), as a user
// dictionary of `size` words.
user_dictionary::UserDictionaryStorage GeneratedWords(int size) {
  user_dictionary::UserDictionaryStorage storage;
  user_dictionary::UserDictionary* dictionary = storage.add_dictionaries();
  std::mt19937 random(1);
  const std::vector<std::string> kana = Util::SplitStringToUtf8Chars(
      "あいうえおかきくけこさしすせそたちつてとなにぬねのはひふへほまみむめも"
      "やゆよらりるれろわをんがぎぐげござじずぜぞだでどばびぶべぼぱぴぷぺぽ");
  for (int i = 0; i < size; ++i) {
    const int length = 2 + static_cast<int>(random() % 5);
    std::string key;
    for (int k = 0; k < length; ++k) key += kana[random() % kana.size()];
    auto* entry = dictionary->add_entries();
    entry->set_key(key);
    entry->set_value(absl::StrCat("語", i));
    entry->set_pos(user_dictionary::UserDictionary::NOUN);
  }
  return storage;
}

int Latency(Engine& engine) {
  engine.GetModulesForTesting().GetUserDictionary().Load(
      GeneratedWords(absl::GetFlag(FLAGS_words)));
  const ConverterInterface& converter = *engine.GetConverter();
  // The texts one after another, cut every --chars characters.
  std::string all, line;
  while (std::getline(std::cin, line)) all += line;
  const size_t length = absl::GetFlag(FLAGS_chars);
  std::vector<std::string> texts;
  for (size_t at = 0; at + length <= Util::CharsLen(all); at += length) {
    texts.emplace_back(Util::Utf8SubString(all, at, length));
  }
  std::vector<double> ms;
  size_t words_put = 0;
  for (int run = 0; run < absl::GetFlag(FLAGS_runs); ++run) {
    for (const std::string& text : texts) {
      const auto start = std::chrono::steady_clock::now();
      const std::vector<VoiceSegment> segments =
          engine::SegmentVoiceResult(converter, text);
      ms.push_back(std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - start)
                       .count());
      for (const VoiceSegment& s : segments) {
        words_put += run == 0 && s.kind == VoiceSegment::Kind::kWord;
      }
    }
  }
  if (ms.empty()) return 1;
  std::sort(ms.begin(), ms.end());
  auto at = [&](double q) {
    return ms[std::min(ms.size() - 1, static_cast<size_t>(q * ms.size()))];
  };
  std::printf(
      "%zu texts of %zu characters, %d words (%zu put), %zu runs: p50 %.2f "
      "ms, p95 %.2f ms, max %.2f ms\n",
      texts.size(), length, absl::GetFlag(FLAGS_words), words_put, ms.size(),
      at(0.5), at(0.95), ms.back());
  return 0;
}

int Run() {
  auto temp_dir = TempDirectory::Default().CreateTempDirectory();
  if (!temp_dir.ok()) return 1;
  SystemUtil::SetUserProfileDirectory(temp_dir->path());
  auto modules =
      engine::Modules::Create(std::make_unique<oss::OssDataManager>());
  if (!modules.ok()) return 1;
  (*modules)->GetUserDictionary().WaitForReloader();
  auto engine = Engine::CreateEngine(*std::move(modules));
  if (!engine.ok()) return 1;
  const std::string mode = absl::GetFlag(FLAGS_mode);
  if (mode == "align") return Align(*(*engine)->GetConverter());
  if (mode == "latency") return Latency(**engine);
  return Probe(*(*engine)->GetConverter());
}

}  // namespace
}  // namespace mozc

int main(int argc, char** argv) {
  absl::ParseCommandLine(argc, argv);
  return mozc::Run();
}
