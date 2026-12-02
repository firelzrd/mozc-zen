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


// The voice segments' dictionary cases (docs/design_doc/voice_segments.md §9
// 3, data/test/voice_segments/voice_dict_cases.tsv) with Mozc's reverse
// conversion on the OSS data set: every case gives the blocks it lists.

#include <cstddef>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "converter/converter_interface.h"
#include "data_manager/oss/oss_data_manager.h"
#include "engine/engine.h"
#include "engine/modules.h"
#include "engine/voice_segmenter.h"
#include "live/voice_segments.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace engine {
namespace {

using live::UserWord;
using live::VoiceSegment;
using live::WordPriority;

// The case's dictionary, with the priorities it gives (Mozc's user
// dictionary has none yet: UserWordPriority).
class CaseWords : public live::UserWordLookup {
 public:
  explicit CaseWords(std::vector<UserWord> words) : words_(std::move(words)) {}
  std::vector<UserWord> LookupPrefix(
      const std::string& reading) const override {
    std::vector<UserWord> found;
    for (const UserWord& word : words_) {
      if (absl::StartsWith(reading, word.reading)) found.push_back(word);
    }
    return found;
  }

 private:
  std::vector<UserWord> words_;
};

// "reading=surface[:priority]", separated by ", ".
std::vector<UserWord> ParseWords(absl::string_view column) {
  std::vector<UserWord> words;
  for (absl::string_view entry :
       absl::StrSplit(column, ", ", absl::SkipEmpty())) {
    UserWord word;
    const std::vector<std::string> priority = absl::StrSplit(entry, ':');
    const std::vector<std::string> pair = absl::StrSplit(priority[0], '=');
    EXPECT_EQ(pair.size(), 2) << entry;
    if (pair.size() != 2) continue;
    word.reading = pair[0];
    word.surface = pair[1];
    if (priority.size() > 1) {
      const std::map<std::string, WordPriority> priorities = {
          {"高", WordPriority::kHigh},
          {"中", WordPriority::kMid},
          {"低", WordPriority::kLow},
          {"抑制", WordPriority::kSuppressed}};
      const auto it = priorities.find(priority[1]);
      EXPECT_NE(it, priorities.end()) << entry;
      if (it != priorities.end()) word.priority = it->second;
    }
    words.push_back(std::move(word));
  }
  return words;
}

std::string Show(const std::vector<VoiceSegment>& segments) {
  std::string out;
  for (const VoiceSegment& s : segments) {
    if (!out.empty()) out += " ";
    switch (s.kind) {
      case VoiceSegment::Kind::kAsr:
        absl::StrAppend(&out, s.surface, "/", s.reading);
        break;
      case VoiceSegment::Kind::kWord:
        absl::StrAppend(&out, "[", s.surface, "/", s.reading, "<", s.asr,
                        s.word_priority == WordPriority::kHigh ? "!" : "",
                        "]");
        break;
      case VoiceSegment::Kind::kOpaque:
        absl::StrAppend(&out, "(", s.surface, ")");
        break;
    }
  }
  return out;
}

class VoiceDictCasesTest : public testing::TestWithTempUserProfile {};

TEST_F(VoiceDictCasesTest, AllCases) {
  std::unique_ptr<Engine> engine =
      Engine::CreateEngine(
          Modules::Create(std::make_unique<oss::OssDataManager>()).value())
          .value();
  const ConverterInterface& converter = *engine->GetConverter();
  const live::ReverseConversion reverse = [&](const std::string& text) {
    return ReversePhrases(converter, text);
  };
  std::ifstream file(testing::GetSourceFileOrDie(
      {"data", "test", "voice_segments", "voice_dict_cases.tsv"}));
  ASSERT_TRUE(file.good());
  std::map<std::string, int> categories;
  int cases = 0;
  std::string line;
  while (std::getline(file, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = absl::StrSplit(line, '\t');
    ASSERT_EQ(f.size(), 5) << line;
    SCOPED_TRACE(absl::StrCat(f[0], " ", f[2]));
    ++cases;
    ++categories[f[1]];
    const CaseWords words(ParseWords(f[3]));
    // Each voice result on its own (D12: no word over two of them).
    std::string shown;
    for (absl::string_view text : absl::StrSplit(f[2], " + ")) {
      const live::AlignedText aligned =
          live::AlignReverse(std::string(text), reverse);
      const std::vector<VoiceSegment> segments =
          live::SegmentVoice(aligned, live::MatchUserWords(aligned, words));
      EXPECT_EQ(live::CheckVoiceSegments(std::string(text), aligned,
                                         segments, words),
                "");
      if (!shown.empty()) shown += " + ";
      shown += Show(segments);
    }
    EXPECT_EQ(shown, f[4]);
  }
  // §9 3: 100 cases or more, 10 or more of each kind.
  EXPECT_GE(cases, 100);
  for (const auto& [category, count] : categories) {
    EXPECT_GE(count, 10) << category;
  }
}

}  // namespace
}  // namespace engine
}  // namespace mozc
