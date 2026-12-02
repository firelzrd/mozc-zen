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


#include "engine/voice_segmenter.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "converter/converter_interface.h"
#include "data_manager/testing/mock_data_manager.h"
#include "engine/engine.h"
#include "engine/modules.h"
#include "live/voice_segments.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace engine {
namespace {

using ::mozc::user_dictionary::UserDictionary;

class VoiceSegmenterTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    engine_ = Engine::CreateEngine(
                  Modules::Create(std::make_unique<testing::MockDataManager>())
                      .value())
                  .value();
  }

  void LoadWords(
      const std::vector<std::tuple<std::string, std::string,
                                   UserDictionary::PosType>>& words,
      const std::vector<UserDictionary::Entry::Priority>& priorities = {}) {
    user_dictionary::UserDictionaryStorage storage;
    UserDictionary* dictionary = storage.add_dictionaries();
    for (size_t i = 0; i < words.size(); ++i) {
      const auto& [key, value, pos] = words[i];
      auto* entry = dictionary->add_entries();
      entry->set_key(key);
      entry->set_value(value);
      entry->set_pos(pos);
      if (i < priorities.size()) entry->set_priority(priorities[i]);
    }
    engine_->GetModulesForTesting().GetUserDictionary().Load(storage);
  }

  const ConverterInterface& converter() { return *engine_->GetConverter(); }

  std::unique_ptr<Engine> engine_;
};

TEST_F(VoiceSegmenterTest, ReversePhrases) {
  const std::optional<std::vector<live::ReversePhrase>> phrases =
      ReversePhrases(converter(), "私の名前は");
  ASSERT_TRUE(phrases.has_value());
  ASSERT_EQ(phrases->size(), 2);
  EXPECT_EQ((*phrases)[0].surface, "私の");
  EXPECT_EQ((*phrases)[0].reading, "わたしの");
  EXPECT_EQ((*phrases)[0].content_surface, "私");
  EXPECT_EQ((*phrases)[0].content_reading, "わたし");
  EXPECT_EQ((*phrases)[1].surface, "名前は");
  EXPECT_EQ((*phrases)[1].reading, "なまえは");
  EXPECT_EQ((*phrases)[1].content_surface, "名前");
  EXPECT_EQ((*phrases)[1].content_reading, "なまえ");
  EXPECT_FALSE(ReversePhrases(converter(), "").has_value());
}

TEST_F(VoiceSegmenterTest, UserDictionaryWords) {
  LoadWords({{"まさひと", "正仁", UserDictionary::FIRST_NAME},
             {"まさ", "雅", UserDictionary::FIRST_NAME},
             {"まさひと", "雅人", UserDictionary::FIRST_NAME},
             {"まさ", "真佐", UserDictionary::SUPPRESSION_WORD},
             {"まさ", "政", UserDictionary::NOUN},
             {"まさ", "政", UserDictionary::SUPPRESSION_WORD},
             {"まさ", "マサ", UserDictionary::SUGGESTION_ONLY},
             {"ひと", "人", UserDictionary::NOUN}});
  const UserDictionaryWords words(*converter().GetUserDictionary());
  std::vector<std::string> found;
  for (const live::UserWord& word : words.LookupPrefix("まさひとさん")) {
    found.push_back(word.reading + ":" + word.surface +
                    (word.priority == live::WordPriority::kSuppressed ? "!"
                     : word.priority == live::WordPriority::kMid      ? ""
                                                                      : "?"));
  }
  // Shortest first, a reading's words in the dictionary's order; a word
  // that is also a suppression word is kSuppressed; suppression words alone
  // and suggestion-only words are not listed. Without a priority, 中.
  std::sort(found.begin(), found.begin() + 2);
  std::sort(found.begin() + 2, found.end());
  EXPECT_EQ(found, std::vector<std::string>({"まさ:政!", "まさ:雅",
                                             "まさひと:正仁",
                                             "まさひと:雅人"}));
  EXPECT_TRUE(words.LookupPrefix("ひ").empty());
  EXPECT_EQ(words.LookupPrefix("ひと").size(), 1);
  EXPECT_TRUE(words.LookupPrefix("").empty());
}

TEST_F(VoiceSegmenterTest, SegmentVoiceResult) {
  // Without words: the reverse conversion's phrases, as recognized.
  std::vector<live::VoiceSegment> segments =
      SegmentVoiceResult(converter(), "私の名前は");
  ASSERT_EQ(segments.size(), 2);
  EXPECT_EQ(segments[0].surface, "私の");
  EXPECT_EQ(segments[0].reading, "わたしの");
  EXPECT_EQ(segments[0].kind, live::VoiceSegment::Kind::kAsr);
  EXPECT_EQ(segments[1].surface, "名前は");
  EXPECT_EQ(segments[1].reading, "なまえは");
  // A word on a content word.
  LoadWords({{"なまえ", "ナマエ", UserDictionary::NOUN}});
  segments = SegmentVoiceResult(converter(), "私の名前は");
  ASSERT_EQ(segments.size(), 3);
  EXPECT_EQ(segments[1].surface, "ナマエ");
  EXPECT_EQ(segments[1].asr, "名前");
  EXPECT_EQ(segments[1].reading, "なまえ");
  EXPECT_EQ(segments[1].kind, live::VoiceSegment::Kind::kWord);
  EXPECT_EQ(segments[1].word_priority, live::WordPriority::kMid);
  EXPECT_EQ(segments[2].surface, "は");
}

// The dictionary's priority (zenz_learning.md §7.5): 低 is not put on a
// voice result, 高 is (and wins over 中 of the same reading).
TEST_F(VoiceSegmenterTest, Priorities) {
  LoadWords({{"なまえ", "ナマエ", UserDictionary::NOUN},
             {"なまえ", "NAME", UserDictionary::NOUN},
             {"わたし", "ワタシ", UserDictionary::NOUN}},
            {UserDictionary::Entry::MEDIUM, UserDictionary::Entry::HIGH,
             UserDictionary::Entry::LOW});
  const UserDictionaryWords words(*converter().GetUserDictionary());
  std::vector<std::string> found;
  for (const live::UserWord& word : words.LookupPrefix("なまえ")) {
    found.push_back(word.surface +
                    (word.priority == live::WordPriority::kHigh  ? ":高"
                     : word.priority == live::WordPriority::kLow ? ":低"
                                                                 : ":中"));
  }
  std::sort(found.begin(), found.end());
  EXPECT_EQ(found, std::vector<std::string>({"NAME:高", "ナマエ:中"}));
  ASSERT_EQ(words.LookupPrefix("わたし").size(), 1);
  EXPECT_EQ(words.LookupPrefix("わたし")[0].priority,
            live::WordPriority::kLow);
  const std::vector<live::VoiceSegment> segments =
      SegmentVoiceResult(converter(), "私の名前は");
  ASSERT_EQ(segments.size(), 3);
  EXPECT_EQ(segments[0].surface, "私の");  // 低: as recognized
  EXPECT_EQ(segments[0].kind, live::VoiceSegment::Kind::kAsr);
  EXPECT_EQ(segments[1].surface, "NAME");
  EXPECT_EQ(segments[1].word_priority, live::WordPriority::kHigh);
}

}  // namespace
}  // namespace engine
}  // namespace mozc
