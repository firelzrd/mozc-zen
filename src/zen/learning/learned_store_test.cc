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

#include "zen/learning/learned_store.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "base/clock_mock.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "composer/composer.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "zen/learning/classifier.h"
#include "zen/learning/learned_store.pb.h"
#include "zenz/learned_bias.h"

namespace mozc::zen {
namespace {

using zenz::LearnedContext;
using zenz::LearnedEntry;
using zenz::LearnedKind;

constexpr Classified kHomophone = {LearnedKind::kHomophone, true};
constexpr Classified kName = {LearnedKind::kName, false};

Correction Fix(std::string reading, std::string original, std::string chosen,
               std::string left = "") {
  Correction c;
  c.reading = std::move(reading);
  c.original = std::move(original);
  c.chosen = std::move(chosen);
  c.context.left = std::move(left);
  return c;
}

// (reading, original, surface) of each entry, least recently recorded first.
std::vector<std::tuple<std::string, std::string, std::string>> Keys(
    const LearnedStore& store) {
  std::vector<std::tuple<std::string, std::string, std::string>> keys;
  for (const LearnedEntry& e : store.GetSnapshot().entries) {
    keys.emplace_back(e.reading, e.original, e.surface);
  }
  return keys;
}

std::vector<std::string> Lefts(const LearnedEntry& entry) {
  std::vector<std::string> lefts;
  for (const LearnedContext& c : entry.contexts) lefts.push_back(c.left);
  return lefts;
}

class LearnedStoreTest : public testing::TestWithTempUserProfile {
 protected:
  LearnedStoreTest()
      : clock_(absl::FromUnixSeconds(1700000000)),
        path_(FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                                 "zen_learning.db")) {}

  ScopedClockMock clock_;
  const std::string path_;
};

TEST_F(LearnedStoreTest, TheNewestCorrectionWins) {
  LearnedStore store("");
  store.Record(Fix("きかい", "機会", "機械"), kHomophone);
  store.Record(Fix("きかい", "機械", "機会"), kHomophone);
  using K = std::tuple<std::string, std::string, std::string>;
  EXPECT_EQ(Keys(store), (std::vector<K>{{"きかい", "機械", "機会"}}));
  // Another reading keeps its own.
  store.Record(Fix("きかいだ", "機会だ", "機械だ"), kHomophone);
  EXPECT_EQ(Keys(store).size(), 2);
}

TEST_F(LearnedStoreTest, KindOfTheLatestRecordAndItsContexts) {
  LearnedStore store("");
  store.Record(Fix("まさひと", "正人", "正仁", "a"), kHomophone);
  store.Record(Fix("まさひと", "正人", "正仁", "b"), kName);
  std::vector<LearnedEntry> entries = store.GetSnapshot().entries;
  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].kind, LearnedKind::kName);
  EXPECT_FALSE(entries[0].triggered);
  EXPECT_EQ(Lefts(entries[0]), (std::vector<std::string>{"a", "b"}));

  // The same context again: the newest; more than eight: the oldest go.
  store.Record(Fix("まさひと", "正人", "正仁", "a"), kHomophone);
  EXPECT_EQ(Lefts(store.GetSnapshot().entries[0]),
            (std::vector<std::string>{"b", "a"}));
  for (int i = 0; i < 8; ++i) {
    store.Record(Fix("まさひと", "正人", "正仁", absl::StrCat(i)), kHomophone);
  }
  entries = store.GetSnapshot().entries;
  EXPECT_EQ(entries[0].kind, LearnedKind::kHomophone);
  EXPECT_TRUE(entries[0].triggered);
  EXPECT_EQ(Lefts(entries[0]),
            (std::vector<std::string>{"0", "1", "2", "3", "4", "5", "6",
                                      "7"}));
}

TEST_F(LearnedStoreTest, TheLeastRecentlyRecordedGoPastTheCap) {
  LearnedStore store("");
  for (size_t i = 0; i < LearnedStore::kMaxEntries; ++i) {
    store.Record(Fix(absl::StrCat("よみ", i), "x", "y"), kHomophone);
    clock_->Advance(absl::Seconds(1));
  }
  // よみ0 recorded again: よみ1 is now the least recent.
  store.Record(Fix("よみ0", "x", "y"), kHomophone);
  store.Record(Fix("あたらしい", "x", "y"), kHomophone);
  const std::vector<LearnedEntry> entries = store.GetSnapshot().entries;
  ASSERT_EQ(entries.size(), LearnedStore::kMaxEntries);
  EXPECT_EQ(entries.front().reading, "よみ2");
  EXPECT_EQ(entries[entries.size() - 2].reading, "よみ0");
  EXPECT_EQ(entries.back().reading, "あたらしい");
}

TEST_F(LearnedStoreTest, ACorrectionOfAReadingTheGateLeftIsNotTriggered) {
  // The trigger waits for the model to write the original; where the
  // original was only the reading the confidence gate left, it did not.
  LearnedStore store("");
  constexpr Classified kOrthographic = {LearnedKind::kOrthographic, true};
  store.Record(Fix("かんじ", "かんじ", "漢字"), kOrthographic);
  Correction gated = Fix("きかい", "きかい", "機械");
  gated.unconverted = true;
  store.Record(gated, kOrthographic);
  const std::vector<LearnedEntry> entries = store.GetSnapshot().entries;
  ASSERT_EQ(entries.size(), 2);
  EXPECT_TRUE(entries[0].triggered);
  EXPECT_FALSE(entries[1].triggered);
}

TEST_F(LearnedStoreTest, DeleteSurface) {
  LearnedStore store("");
  store.Record(Fix("きかい", "機会", "機械"), kHomophone);
  store.Record(Fix("きかい", "器械", "機械"), kHomophone);
  store.Record(Fix("きかい", "機械", "器械"), kHomophone);
  store.Record(Fix("きかいだ", "機会だ", "機械"), kHomophone);
  const uint64_t generation = store.generation();
  store.DeleteSurface("きかい", "機械");
  using K = std::tuple<std::string, std::string, std::string>;
  EXPECT_EQ(Keys(store), (std::vector<K>{{"きかい", "機械", "器械"},
                                         {"きかいだ", "機会だ", "機械"}}));
  EXPECT_GT(store.generation(), generation);
  // Nothing to delete: no change.
  const uint64_t after = store.generation();
  store.DeleteSurface("きかい", "機械");
  EXPECT_EQ(store.generation(), after);
}

TEST_F(LearnedStoreTest, ClearRemovesTheEntriesAndTheFile) {
  {
    LearnedStore store(path_);
    store.Record(Fix("きかい", "機会", "機械"), kHomophone);
    store.WaitForWrites();
    EXPECT_OK(FileUtil::FileExists(path_));
    const uint64_t generation = store.generation();
    store.Clear();
    EXPECT_TRUE(store.GetSnapshot().entries.empty());
    EXPECT_GT(store.generation(), generation);
    store.WaitForWrites();
    EXPECT_FALSE(FileUtil::FileExists(path_).ok());
  }
  // A file not read yet is cleared too.
  {
    LearnedStore store(path_);
    store.Record(Fix("きかい", "機会", "機械"), kHomophone);
  }
  {
    LearnedStore store(path_);
    store.Clear();
  }
  LearnedStore store(path_);
  EXPECT_TRUE(store.GetSnapshot().entries.empty());
}

std::vector<uint32_t> Counts(const LearnedEntry& entry) {
  std::vector<uint32_t> counts;
  for (const LearnedContext& c : entry.contexts) counts.push_back(c.count);
  return counts;
}

TEST_F(LearnedStoreTest, ARepeatedCorrectionCountsUpToTheCap) {
  LearnedStore store("");
  // Once: 1.
  store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
  EXPECT_EQ(Counts(store.GetSnapshot().entries[0]), std::vector<uint32_t>({1}));
  // The same key and context again (the output was still wrong): n + 1, up
  // to kMaxCount.
  for (uint32_t n = 2; n <= 14; ++n) {
    store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
    EXPECT_EQ(Counts(store.GetSnapshot().entries[0]),
              std::vector<uint32_t>({std::min(n, LearnedStore::kMaxCount)}));
  }
}

TEST_F(LearnedStoreTest, AnotherContextIsAnotherCount) {
  LearnedStore store("");
  store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
  store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
  store.Record(Fix("いま", "今", "いま", "b"), kHomophone);
  const LearnedEntry entry = store.GetSnapshot().entries[0];
  ASSERT_EQ(entry.contexts.size(), 2);
  EXPECT_EQ(entry.contexts[0].left, "a");
  EXPECT_EQ(entry.contexts[0].count, 2);
  EXPECT_EQ(entry.contexts[1].left, "b");
  EXPECT_EQ(entry.contexts[1].count, 1);
}

TEST_F(LearnedStoreTest, TheOppositeCorrectionInTheSameContextStartsAtOne) {
  LearnedStore store("");
  store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
  store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
  // The new correction wins where it was made: the old one goes, the new
  // one starts at 1.
  store.Record(Fix("いま", "いま", "今", "a"), kHomophone);
  const std::vector<LearnedEntry> entries = store.GetSnapshot().entries;
  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].surface, "今");
  EXPECT_EQ(Counts(entries[0]), std::vector<uint32_t>({1}));
}

TEST_F(LearnedStoreTest, TheCountIsKeptInTheFile) {
  {
    LearnedStore store(path_);
    for (int i = 0; i < 3; ++i) {
      store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
    }
  }
  LearnedStore store(path_);
  EXPECT_EQ(Counts(store.GetSnapshot().entries[0]), std::vector<uint32_t>({3}));
}

TEST_F(LearnedStoreTest, AFileWrittenBeforeHasNoCountAndReadsAsOne) {
  {
    LearnedStoreData data;
    data.set_version(LearnedStore::kVersion);
    LearnedRecord& record = *data.add_records();
    record.set_reading("いま");
    record.set_original("今");
    record.set_surface("いま");
    record.set_kind(LearnedRecord::HOMOPHONE);
    record.add_contexts()->set_left("a");  // no count
    ASSERT_TRUE(FileUtil::SetContents(path_, data.SerializeAsString()).ok());
  }
  LearnedStore store(path_);
  EXPECT_EQ(Counts(store.GetSnapshot().entries[0]), std::vector<uint32_t>({1}));
}

TEST_F(LearnedStoreTest, PersistenceRoundTrip) {
  {
    LearnedStore store(path_);
    Correction c = Fix("まさひと", "正人", "正仁", "a");
    c.context.left2 = "b";
    c.context.right = "さん";
    store.Record(c, kName);
    clock_->Advance(absl::Seconds(1));
    store.Record(Fix("こと", "事", "こと", "c"),
                 {LearnedKind::kOrthographic, true});
    // Written at the latest when the store goes.
  }
  LearnedStore store(path_);
  EXPECT_EQ(store.generation(), 0);  // reading the file is no change
  const std::vector<LearnedEntry> entries = store.GetSnapshot().entries;
  ASSERT_EQ(entries.size(), 2);
  EXPECT_EQ(entries[0].reading, "まさひと");
  EXPECT_EQ(entries[0].original, "正人");
  EXPECT_EQ(entries[0].surface, "正仁");
  EXPECT_EQ(entries[0].kind, LearnedKind::kName);
  EXPECT_FALSE(entries[0].triggered);
  ASSERT_EQ(entries[0].contexts.size(), 1);
  EXPECT_EQ(entries[0].contexts[0].left, "a");
  EXPECT_EQ(entries[0].contexts[0].left2, "b");
  EXPECT_EQ(entries[0].contexts[0].right, "さん");
  EXPECT_EQ(entries[1].surface, "こと");
  EXPECT_EQ(entries[1].kind, LearnedKind::kOrthographic);
  EXPECT_TRUE(entries[1].triggered);

  // The order of recording is kept: the older entry goes first.
  for (size_t i = 0; i + 1 < LearnedStore::kMaxEntries; ++i) {
    store.Record(Fix(absl::StrCat("よみ", i), "x", "y"), kHomophone);
  }
  EXPECT_EQ(store.GetSnapshot().entries.front().surface, "こと");
}

TEST_F(LearnedStoreTest, TheLossesAreKeptInTheFile) {
  {
    LearnedStoreData data;
    data.set_version(LearnedStore::kVersion);
    LearnedRecord& record = *data.add_records();
    record.set_reading("いま");
    record.set_original("今");
    record.set_surface("いま");
    record.set_kind(LearnedRecord::HOMOPHONE);
    LearnedRecord::Context& context = *record.add_contexts();
    context.set_left("a");
    context.set_losses(2);
    ASSERT_OK(FileUtil::SetContents(path_, data.SerializeAsString()));
  }
  {
    LearnedStore store(path_);
    ASSERT_EQ(store.GetSnapshot().entries.size(), 1);
    EXPECT_EQ(store.GetSnapshot().entries[0].contexts[0].losses, 2);
    // Written again with a correction in another context.
    store.Record(Fix("いま", "今", "いま", "b"), kHomophone);
  }
  LearnedStore store(path_);
  const std::vector<LearnedEntry> entries = store.GetSnapshot().entries;
  ASSERT_EQ(entries.size(), 1);
  ASSERT_EQ(entries[0].contexts.size(), 2);
  EXPECT_EQ(entries[0].contexts[0].losses, 2);
  EXPECT_EQ(entries[0].contexts[1].losses, 0);
}

TEST_F(LearnedStoreTest, ALossIsCountedInItsContextOnly) {
  std::vector<LearnedEntry> entries;
  {
  LearnedStore store(path_);
  Correction c = Fix("ほんこん", "ホンコン", "香港", "");
  c.context.right = "はいいまち";
  store.Record(c, {LearnedKind::kOrthographic, true});
  const zenz::AppliedUnit unit{"ほんこん", "ホンコン", "香港"};
  zenz::LearnedContext other;
  other.right = "はいいげいにん";
  EXPECT_TRUE(store.RecordLoss(unit, other));
  EXPECT_TRUE(store.RecordLoss(unit, other));
  entries = store.GetSnapshot().entries;
  ASSERT_EQ(entries.size(), 1);
  ASSERT_EQ(entries[0].contexts.size(), 2);
  // The context of the correction is as it was.
  EXPECT_EQ(entries[0].contexts[0].right, "はいいまち");
  EXPECT_EQ(entries[0].contexts[0].count, 1);
  EXPECT_EQ(entries[0].contexts[0].losses, 0);
  // The other is known by its losses: it claims nothing.
  EXPECT_EQ(entries[0].contexts[1].right, "はいいげいにん");
  EXPECT_EQ(entries[0].contexts[1].count, 0);
  EXPECT_EQ(entries[0].contexts[1].losses, 2);
  // A correction made there later counts a win beside its losses.
  Correction again = Fix("ほんこん", "ホンコン", "香港", "");
  again.context.right = "はいいげいにん";
  store.Record(again, {LearnedKind::kOrthographic, true});
  entries = store.GetSnapshot().entries;
  ASSERT_EQ(entries[0].contexts.size(), 2);
  EXPECT_EQ(entries[0].contexts[1].count, 1);
  EXPECT_EQ(entries[0].contexts[1].losses, 2);
  // An entry that is not there: nothing.
  EXPECT_FALSE(store.RecordLoss({"ほんこん", "ホンコン", "本こん"}, other));
  }
  // Kept in the file.
  LearnedStore reread(path_);
  entries = reread.GetSnapshot().entries;
  ASSERT_EQ(entries.size(), 1);
  EXPECT_EQ(entries[0].contexts[1].losses, 2);
}

// The context tree (zenz_learning.md section 10.4): the bag of words of the
// sentence is part of the context.
TEST_F(LearnedStoreTest, TheSameLeftAndRightInAnotherSentenceIsAnotherContext) {
  std::vector<LearnedEntry> entries;
  {
    LearnedStore store(path_);
    Correction geininn = Fix("ほんこん", "香港", "ホンコン", "");
    geininn.context.right = "はきのうのまえにみた";
    geininn.context.words = {3, 5, 9};
    store.Record(geininn, {LearnedKind::kOrthographic, true});
    // The opposite correction in the same left and right, in a sentence of
    // other words: the first is kept (without the bag it would be removed).
    Correction machi = Fix("ほんこん", "ホンコン", "香港", "");
    machi.context.right = "はきのうのまえにみた";
    machi.context.words = {4, 5, 11};
    store.Record(machi, {LearnedKind::kOrthographic, true});
    EXPECT_EQ(Keys(store).size(), 2);
    // The same sentence again: the opposite is removed there, as before.
    Correction again = Fix("ほんこん", "香港", "ホンコン", "");
    again.context.right = "はきのうのまえにみた";
    again.context.words = {4, 5, 11};
    store.Record(again, {LearnedKind::kOrthographic, true});
    entries = store.GetSnapshot().entries;
    ASSERT_EQ(entries.size(), 1);
    EXPECT_EQ(entries[0].surface, "ホンコン");
    ASSERT_EQ(entries[0].contexts.size(), 2);
    EXPECT_EQ(entries[0].contexts[0].words, (std::vector<uint32_t>{3, 5, 9}));
    EXPECT_EQ(entries[0].contexts[1].words, (std::vector<uint32_t>{4, 5, 11}));
  }
  // Kept in the file, sorted.
  LearnedStore reread(path_);
  entries = reread.GetSnapshot().entries;
  ASSERT_EQ(entries.size(), 1);
  ASSERT_EQ(entries[0].contexts.size(), 2);
  EXPECT_EQ(entries[0].contexts[1].words, (std::vector<uint32_t>{4, 5, 11}));
}

TEST_F(LearnedStoreTest, AFileOfTheFormatBefore140IsNotRead) {
  // The 1.3.x file (version 1) is never read: the learning is reset once
  // when Mozc Zen is updated (ZenMigration), whatever was left.
  LearnedStoreData data;
  data.set_version(1);
  LearnedRecord& record = *data.add_records();
  record.set_reading("きかい");
  record.set_original("機会");
  record.set_surface("機械");
  record.add_contexts()->set_left("a");
  ASSERT_OK(FileUtil::SetContents(path_, data.SerializeAsString()));
  LearnedStore store(path_);
  EXPECT_TRUE(store.GetSnapshot().entries.empty());
}

TEST_F(LearnedStoreTest, AFileOfAnotherVersionIsNotRead) {
  LearnedStoreData data;
  data.set_version(LearnedStore::kVersion + 1);
  LearnedRecord& record = *data.add_records();
  record.set_reading("きかい");
  record.set_original("機会");
  record.set_surface("機械");
  ASSERT_OK(FileUtil::SetContents(path_, data.SerializeAsString()));
  LearnedStore store(path_);
  EXPECT_TRUE(store.GetSnapshot().entries.empty());

  ASSERT_OK(FileUtil::SetContents(path_, "broken"));
  LearnedStore broken(path_);
  EXPECT_TRUE(broken.GetSnapshot().entries.empty());
}

// The file of version 2 (the development builds of 1.4.0, before the form
// layer) is not read, and kept beside as .v2.
TEST_F(LearnedStoreTest, AFileOfVersion2IsKeptBesideNotRead) {
  LearnedStoreData data;
  data.set_version(2);
  LearnedRecord& record = *data.add_records();
  record.set_reading("きかい");
  record.set_original("機会");
  record.set_surface("機械");
  ASSERT_OK(FileUtil::SetContents(path_, data.SerializeAsString()));
  {
    LearnedStore store(path_);
    EXPECT_TRUE(store.GetSnapshot().entries.empty());
  }
  const absl::StatusOr<std::string> kept =
      FileUtil::GetContents(absl::StrCat(path_, ".v2"));
  ASSERT_OK(kept);
  EXPECT_EQ(*kept, data.SerializeAsString());
}

TEST(MayLearnTest, AsMozcsOwnLearning) {
  const config::Config config;
  const commands::Request request;
  const composer::Composer composer;
  EXPECT_TRUE(MayLearn(ConversionRequestBuilder()
                           .SetConfig(config)
                           .SetRequest(request)
                           .SetComposer(composer)
                           .Build()));
  // Incognito: the config's, the client's request's, the commit's.
  {
    config::Config incognito;
    incognito.set_incognito_mode(true);
    EXPECT_FALSE(MayLearn(ConversionRequestBuilder()
                              .SetConfig(incognito)
                              .SetRequest(request)
                              .SetComposer(composer)
                              .Build()));
  }
  {
    commands::Request incognito;
    incognito.set_is_incognito_mode(true);
    EXPECT_FALSE(MayLearn(ConversionRequestBuilder()
                              .SetConfig(config)
                              .SetRequest(incognito)
                              .SetComposer(composer)
                              .Build()));
  }
  {
    ConversionRequest::Options options;
    options.incognito_mode = true;
    EXPECT_FALSE(MayLearn(ConversionRequestBuilder()
                              .SetConfig(config)
                              .SetRequest(request)
                              .SetComposer(composer)
                              .SetOptions(std::move(options))
                              .Build()));
  }
  // The history learning level: DEFAULT only.
  for (const config::Config::HistoryLearningLevel level :
       {config::Config::READ_ONLY, config::Config::NO_HISTORY}) {
    config::Config not_default;
    not_default.set_history_learning_level(level);
    EXPECT_FALSE(MayLearn(ConversionRequestBuilder()
                              .SetConfig(not_default)
                              .SetRequest(request)
                              .SetComposer(composer)
                              .Build()));
  }
  // A password field.
  composer::Composer password;
  password.SetInputFieldType(commands::Context::PASSWORD);
  EXPECT_FALSE(MayLearn(ConversionRequestBuilder()
                            .SetConfig(config)
                            .SetRequest(request)
                            .SetComposer(password)
                            .Build()));
}

}  // namespace
TEST_F(LearnedStoreTest, AnOppositeCorrectionInAnotherContextKeepsBoth) {
  LearnedStore store("");
  Correction a;
  a.reading = "いま";
  a.original = "今";
  a.chosen = "いま";
  a.context.right_end = true;
  store.Record(a, {LearnedKind::kOrthographic, true});
  Correction b = a;
  b.original = "いま";
  b.chosen = "今";
  b.context.right_end = false;
  b.context.right = "やってます";
  store.Record(b, {LearnedKind::kOrthographic, true});
  EXPECT_EQ(store.GetSnapshot().entries.size(), 2u);
  // The same context again, the other way: the older entry loses it and,
  // without context, goes.
  Correction c = a;
  c.original = "いま";
  c.chosen = "今";
  store.Record(c, {LearnedKind::kOrthographic, true});
  const auto entries = store.GetSnapshot().entries;
  ASSERT_EQ(entries.size(), 1u);
  EXPECT_EQ(entries[0].surface, "今");
  EXPECT_EQ(entries[0].contexts.size(), 2u);
}

TEST_F(LearnedStoreTest, TheGapMeasuredIsSetForItsContextAndKeptInTheFile) {
  {
    LearnedStore store(path_);
    store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
    store.Record(Fix("いま", "今", "いま", "b"), kHomophone);
    EXPECT_EQ(store.GetSnapshot().entries[0].contexts[0].gap_model, 0);
    EXPECT_TRUE(store.SetGap(Fix("いま", "今", "いま", "a"), 2.5, 77));
    EXPECT_FALSE(store.SetGap(Fix("いま", "今", "いま", "c"), 1.0, 77));
    EXPECT_FALSE(store.SetGap(Fix("きかい", "機会", "機械", "a"), 1.0, 77));
    const LearnedEntry entry = store.GetSnapshot().entries[0];
    EXPECT_EQ(entry.contexts[0].gap_model, 77);
    EXPECT_DOUBLE_EQ(entry.contexts[0].gap, 2.5);
    EXPECT_EQ(entry.contexts[1].gap_model, 0);
    EXPECT_TRUE(store.SetGap(Fix("いま", "今", "いま", "b"), -1.0, 77));
    EXPECT_DOUBLE_EQ(store.GetSnapshot().entries[0].contexts[1].gap, 0.0);
  }
  LearnedStore store(path_);
  const LearnedEntry entry = store.GetSnapshot().entries[0];
  EXPECT_EQ(entry.contexts[0].gap_model, 77);
  EXPECT_DOUBLE_EQ(entry.contexts[0].gap, 2.5);
}

TEST_F(LearnedStoreTest, TheGapHoldsUntilTheCorrectionIsMeasuredAgain) {
  LearnedStore store("");
  store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
  ASSERT_TRUE(store.SetGap(Fix("いま", "今", "いま", "a"), 2.5, 77));
  store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
  LearnedEntry entry = store.GetSnapshot().entries[0];
  EXPECT_EQ(entry.contexts[0].count, 2);
  EXPECT_DOUBLE_EQ(entry.contexts[0].gap, 2.5);
  ASSERT_TRUE(store.SetGap(Fix("いま", "今", "いま", "a"), 4.0, 77));
  EXPECT_DOUBLE_EQ(store.GetSnapshot().entries[0].contexts[0].gap, 4.0);
}

TEST_F(LearnedStoreTest, AFileWrittenBeforeHasNoGap) {
  {
    LearnedStoreData data;
    data.set_version(LearnedStore::kVersion);
    LearnedRecord& record = *data.add_records();
    record.set_reading("いま");
    record.set_original("今");
    record.set_surface("いま");
    record.set_kind(LearnedRecord::HOMOPHONE);
    record.add_contexts()->set_left("a");  // no gap
    ASSERT_TRUE(FileUtil::SetContents(path_, data.SerializeAsString()).ok());
  }
  LearnedStore store(path_);
  const LearnedEntry entry = store.GetSnapshot().entries[0];
  EXPECT_EQ(entry.contexts[0].gap_model, 0);
  EXPECT_DOUBLE_EQ(entry.contexts[0].gap, 0.0);
}

TEST_F(LearnedStoreTest, AnotherWordInTheSameContextReplacesTheFirst) {
  LearnedStore store("");
  store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
  store.Record(Fix("いま", "今", "いま", "a"), kHomophone);
  store.Record(Fix("いま", "今", "居間", "a"), kHomophone);
  using K = std::tuple<std::string, std::string, std::string>;
  EXPECT_EQ(Keys(store), (std::vector<K>{{"いま", "今", "居間"}}));
  EXPECT_EQ(Counts(store.GetSnapshot().entries[0]), std::vector<uint32_t>({1}));
  store.Record(Fix("いま", "今", "いま", "b"), kHomophone);
  store.Record(Fix("いま", "今", "居間", "c"), kHomophone);
  EXPECT_EQ(Keys(store).size(), 2);
  for (const LearnedEntry& e : store.GetSnapshot().entries) {
    if (e.surface == "いま") {
      EXPECT_EQ(Lefts(e), std::vector<std::string>({"b"}));
    }
    if (e.surface == "居間") {
      EXPECT_EQ(Lefts(e), (std::vector<std::string>{"a", "c"}));
    }
  }
}

}  // namespace mozc::zen
