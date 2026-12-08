// Copyright 2010-2021, Google Inc.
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

#include "prediction/user_history_storage.h"

#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "base/number_util.h"
#include "base/thread.h"
#include "config/character_form_manager.h"
#include "protocol/config.pb.h"
#include "storage/encrypted_string_storage.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/test_peer.h"

namespace mozc::prediction {

using Entry = UserHistoryStorage::Entry;

Entry MakeEntry(int i) {
  Entry entry;
  entry.set_key(absl::StrCat("key", i));
  entry.set_value(absl::StrCat("value", i));
  return entry;
}

class UserHistoryStorageTest : public testing::TestWithTempUserProfile {};

class UserHistoryStorageTestPeer
    : public testing::TestPeer<UserHistoryStorage> {
 public:
  PEER_STATIC_METHOD(FingerprintDepereated);
  PEER_STATIC_METHOD(MigrateNextEntries);
};

// Misuse is a compile error, not a runtime check (prediction_history.md §2.2).
namespace {
using ConversionView = UserHistoryStorage::ConversionView;
using PredictionView = UserHistoryStorage::PredictionView;
using ForEachFunc = absl::FunctionRef<bool(uint64_t, const Entry&)>;

// A view is only made by the storage.
static_assert(!std::is_default_constructible_v<ConversionView>);
static_assert(!std::is_default_constructible_v<PredictionView>);
static_assert(!std::is_constructible_v<ConversionView, const UserHistoryStorage*>);
static_assert(!std::is_constructible_v<PredictionView, const UserHistoryStorage*>);
// Conversion code takes a ConversionView: a PredictionView cannot be passed
// as one, and a ConversionView has no way to the prediction-only entries.
static_assert(!std::is_convertible_v<PredictionView, ConversionView>);
static_assert(!std::is_convertible_v<ConversionView, PredictionView>);
// (requires-expressions are checked through concepts: in a template.)
template <typename T>
concept CanForEachPredictionOnly =
    requires(const T& v, ForEachFunc f) { v.ForEachPredictionOnly(f); };
template <typename T>
concept CanNormal = requires(const T& v) { v.normal(); };
template <typename T>
concept CanInsertRaw = requires(T& s, uint64_t fp) { s.Insert(fp); } ||
                       requires(T& s, Entry e) { s.Insert(e); };
template <typename T>
concept CanLookup = requires(const T& s, uint64_t fp) { s.Lookup(fp); };
template <typename T>
concept CanForEach = requires(const T& s, ForEachFunc f) { s.ForEach(f); };
template <typename T>
concept CanHead = requires(const T& s) { s.Head(); };

static_assert(!CanForEachPredictionOnly<ConversionView>);
static_assert(CanForEachPredictionOnly<PredictionView>);
static_assert(!CanNormal<ConversionView>);
static_assert(CanNormal<PredictionView>);
// The storage itself has no read of a kind-blind history and no raw insert:
// a read takes a view, a write says what it is (Learn, Observe).
static_assert(!CanInsertRaw<UserHistoryStorage>);
static_assert(!CanLookup<UserHistoryStorage>);
static_assert(!CanForEach<UserHistoryStorage>);
static_assert(!CanHead<UserHistoryStorage>);
}  // namespace

TEST_F(UserHistoryStorageTest, BasicTest) {
  UserHistoryStorage storage;
  storage.Wait();

  EXPECT_TRUE(storage.IsEmpty());
  EXPECT_FALSE(storage.conversion_view().Head());
  EXPECT_FALSE(storage.conversion_view().HeadNext());

  std::vector<Entry> entries;

  // Insert new entries.
  for (int i = 0; i < 100; ++i) {
    Entry entry = MakeEntry(i);
    entries.push_back(entry);
    storage.Learn(std::move(entry));
  }

  EXPECT_FALSE(storage.IsEmpty());

  // Serialization.
  // (Whether the syncer is still running right after the start is up to the
  // scheduler: only that it is not running after Wait() is asserted.)
  storage.AsyncSave();
  storage.Wait();
  EXPECT_FALSE(storage.IsSyncerRunning());

  storage.AsyncLoad();
  storage.Wait();
  EXPECT_FALSE(storage.IsSyncerRunning());
  EXPECT_FALSE(storage.IsEmpty());

  // immutable lookup. LRU order is not updated.
  for (const Entry& entry : entries) {
    const uint64_t fp = UserHistoryStorage::Fingerprint(entry);
    EXPECT_TRUE(storage.Contains(fp));
    const auto snapshot = storage.prediction_view().Lookup(fp);
    EXPECT_TRUE(snapshot);
    EXPECT_EQ(snapshot->key(), entry.key());
    EXPECT_EQ(snapshot->value(), entry.value());
  }

  // mutable lookup. LRU order is not updated.
  for (const Entry& entry : entries) {
    const uint64_t fp = UserHistoryStorage::Fingerprint(entry);
    EXPECT_TRUE(storage.Contains(fp));
    auto snapshot = storage.MutableLookup(fp);
    EXPECT_TRUE(snapshot);
    EXPECT_EQ(snapshot->key(), entry.key());
    EXPECT_EQ(snapshot->value(), entry.value());
    snapshot->set_removed(true);

    // const_snapshot refers to the same entry.
    const auto const_snapshot = storage.prediction_view().Lookup(fp);
    EXPECT_EQ(const_snapshot.get(), snapshot.get());
    EXPECT_TRUE(const_snapshot->removed());
    snapshot->set_removed(false);
    EXPECT_FALSE(const_snapshot->removed());
  }

  // Head
  {
    auto head = storage.conversion_view().Head();
    EXPECT_TRUE(head);
    EXPECT_EQ(head->key(), "key99");
    EXPECT_EQ(head->value(), "value99");

    auto head_next = storage.conversion_view().HeadNext();
    EXPECT_EQ(head_next->key(), "key98");
    EXPECT_EQ(head_next->value(), "value98");
  }

  // ForEach.
  {
    auto it = entries.rbegin();
    storage.prediction_view().ForEach([&](uint64_t fp, const Entry& entry) {
      EXPECT_TRUE(storage.Contains(fp));
      auto snapshot = storage.MutableLookup(fp);
      EXPECT_EQ(snapshot->key(), it->key());
      EXPECT_EQ(snapshot->value(), it->value());
      ++it;
      return true;
    });

    int num_iterations = 0;
    storage.prediction_view().ForEach([&](uint64_t fp, const Entry& entry) {
      EXPECT_TRUE(storage.Contains(fp));
      return ++num_iterations < 10;
    });
    EXPECT_EQ(num_iterations, 10);
  }

  // FindIf
  {
    constexpr absl::string_view kValue = "value95";
    auto found_snapshot = storage.conversion_view().FindIf([&](uint64_t fp, const Entry& entry) {
      return entry.value() == kValue;
    });
    EXPECT_TRUE(found_snapshot);
    EXPECT_EQ(found_snapshot, storage.prediction_view().Lookup(*found_snapshot));
    EXPECT_EQ(found_snapshot->value(), kValue);

    auto not_found_snapshot =
        storage.conversion_view().FindIf([&](uint64_t fp, const Entry& entry) {
          return entry.value() == "NOT_FOUND";
        });
    EXPECT_FALSE(not_found_snapshot);

    for (int size = 0; size < 10; ++size) {
      auto snapshot = storage.conversion_view().FindIf(
          [&](uint64_t fp, const Entry& entry) {
            return entry.value() == kValue;
          },
          size);
      if (size >= 5) {
        EXPECT_TRUE(snapshot);
        EXPECT_EQ(snapshot, storage.prediction_view().Lookup(*snapshot));
        EXPECT_EQ(snapshot->value(), kValue);
      } else {
        EXPECT_FALSE(snapshot);
      }
    }
  }

  // Insert new entry.
  {
    const Entry entry = MakeEntry(10000);
    storage.Learn(entry);
    auto head = storage.conversion_view().Head();
    EXPECT_EQ(entry.key(), head->key());
    EXPECT_EQ(entry.value(), head->value());
  }

  // Delete entries.
  {
    std::vector<uint64_t> fps;
    for (int i = 0; i < 50; ++i) {
      Entry entry = MakeEntry(i);
      fps.emplace_back(UserHistoryStorage::Fingerprint(entry));
    }

    storage.Erase(fps);

    for (uint64_t fp : fps) {
      EXPECT_FALSE(storage.Contains(fp));
    }

    for (int i = 50; i < 100; ++i) {
      EXPECT_TRUE(storage.Contains(MakeEntry(i)));
    }
  }

  // Clears. empty data must be serialized.
  storage.Clear();
  EXPECT_TRUE(storage.IsEmpty());

  storage.AsyncLoad();
  storage.Wait();
  EXPECT_TRUE(storage.IsEmpty());
}

TEST_F(UserHistoryStorageTest, MultiThreadsTest) {
  TempFile file(testing::MakeTempFileOrDie());
  UserHistoryStorage storage(file.path());

  std::vector<Thread> threads;

  constexpr int kNumThreads = 32;

  // Access the storage from multiple threads.
  for (int i = 0; i < kNumThreads; ++i) {
    threads.emplace_back(Thread([&, i] {
      for (int repeat = 0; repeat < 10; ++repeat) {
        storage.AsyncSave();

        for (int n = 0; n < 100; ++n) {
          Entry entry = MakeEntry(i * n);
          storage.Learn(std::move(entry));
        }

        for (int n = 0; n < 100; ++n) {
          Entry entry = MakeEntry(i * n);
          const uint64_t fp = UserHistoryStorage::Fingerprint(entry);
          if (storage.Contains(fp)) {
            const auto snapshot = storage.prediction_view().Lookup(fp);
            if (snapshot) {
              EXPECT_EQ(entry.key(), snapshot->key());
              EXPECT_EQ(entry.value(), snapshot->value());
            }
          }
        }
      }

      storage.prediction_view().ForEach([&](uint64_t fp, const Entry& entry) {
        EXPECT_TRUE(storage.Contains(fp));
        return true;
      });
    }));
  }

  for (Thread& thread : threads) {
    thread.Join();
  }
}

TEST_F(UserHistoryStorageTest, UniqueLockTest) {
  UserHistoryStorage storage;

  std::vector<Thread> threads;

  constexpr int kNumThreads = 32;

  // Access the storage from multiple threads.
  std::string buffer;  // std::string is not thread-safe
  for (int i = 0; i < kNumThreads; ++i) {
    threads.emplace_back(Thread([&] {
      for (int n = 0; n < 1000; ++n) {
        auto lock = storage.AcquireUniqueLock();
        buffer += ' ';
      }
    }));
  }

  for (Thread& thread : threads) {
    thread.Join();
  }
}

TEST_F(UserHistoryStorageTest, SyncTest) {
  const TempFile file = testing::MakeTempFileOrDie();

  UserHistoryStorage storage(file.path());

  storage.Wait();
  storage.Learn(MakeEntry(0));
  storage.Save();

  // Removes the file
  FileUtil::UnlinkIfExists(file.path()).IgnoreError();

  storage.Save();

  // File doesn't exist as no mutable operation is executed.
  EXPECT_FALSE(FileUtil::FileExists(file.path()).ok());

  // File is created.
  storage.Learn(MakeEntry(1000));
  storage.Save();
  EXPECT_OK(FileUtil::FileExists(file.path()));

  // When cleared, file is removed.
  storage.Clear();
  EXPECT_FALSE(FileUtil::FileExists(file.path()).ok());
}

TEST_F(UserHistoryStorageTest, CancelTest) {
  const TempFile file = testing::MakeTempFileOrDie();

  {
    UserHistoryStorage storage(file.path());
    storage.Wait();
    for (int i = 0; i < 100; ++i) {
      Entry entry = MakeEntry(i);
      storage.Learn(std::move(entry));
    }
  }

  EXPECT_OK(FileUtil::FileExists(file.path()));

  auto check_serialized_data = [&]() {
    UserHistoryStorage storage(file.path());
    storage.Wait();
    for (int i = 0; i < 100; ++i) {
      const Entry entry = MakeEntry(i);
      EXPECT_TRUE(storage.Contains(UserHistoryStorage::Fingerprint(entry)));
    }
  };

  check_serialized_data();

  {
    // destructor is called immediately via cancel operation.
    // The file must be kept.
    UserHistoryStorage storage(file.path());
  }

  EXPECT_OK(FileUtil::FileExists(file.path()));

  check_serialized_data();
}

TEST_F(UserHistoryStorageTest, MigrateNextEntriesTest) {
  mozc::user_history_predictor::UserHistory proto;

  for (int i = 0; i < 100; ++i) {
    Entry* entry = proto.add_entries();
    *entry = MakeEntry(i);
    for (int k = i + 1; k < i + 5 && k < 100; ++k) {
      const uint32_t fp = UserHistoryStorageTestPeer::FingerprintDepereated(
          absl::StrCat("key", k), absl::StrCat("value", k));
      entry->add_next_entries_deprecated()->set_entry_fp(fp);
    }
  }

  UserHistoryStorageTestPeer::MigrateNextEntries(&proto);

  for (int i = 0; i < 100; ++i) {
    const auto& entry = proto.entries(i);
    EXPECT_EQ(entry.next_entries_deprecated_size(), 0);
    int s = 0;
    for (int k = i + 1; k < i + 5 && k < 100; ++k) {
      const uint64_t fp = UserHistoryStorage::Fingerprint(
          absl::StrCat("key", k), absl::StrCat("value", k));
      EXPECT_EQ(entry.next_entry_fps(s++), fp);
    }
    EXPECT_EQ(entry.next_entry_fps_size(), s);
  }
}

TEST_F(UserHistoryStorageTest, UserHistoryStorageContainingInvalidEntries) {
  user_history_predictor::UserHistory history;

  // Invalid UTF8.
  for (const absl::string_view value : {
           "abc",  // valid
           "\xC2\xC2 ",
           "\xE0\xE0\xE0 ",
           "\xF0\xF0\xF0\xF0 ",
           "\xFF ",
           "\xFE ",
           "\xC0\xAF",
           "\xE0\x80\xAF",
           // Real-world examples from b/116826494.
           "\xEF",
           "\xBC\x91\xE5",
       }) {
    auto* entry = history.add_entries();
    entry->set_key("key");
    entry->set_value(value);
  }

  TempFile file(testing::MakeTempFileOrDie());
  // Write directly to the file to keep invalid entries for testing.
  storage::EncryptedStringStorage file_storage(file.path());
  ASSERT_TRUE(file_storage.Save(history.SerializeAsString()));

  UserHistoryStorage storage(file.path());
  storage.Wait();

  int valid_num = 0;
  storage.prediction_view().ForEach(
      [&valid_num](uint64_t fp, const UserHistoryStorage::Entry& entry) {
        ++valid_num;
        return true;
      });

  EXPECT_EQ(valid_num, 1);
}

TEST_F(UserHistoryStorageTest, CharacterFormStorageTest) {
  const TempFile file = testing::MakeTempFileOrDie();
  auto* manager = config::CharacterFormManager::GetCharacterFormManager();
  manager->SetDefaultRule();
  manager->ClearHistory();

  {
    UserHistoryStorage storage(file.path());
    storage.Wait();

    manager->SetCharacterForm("012", config::Config::HALF_WIDTH);
    manager->SetCharacterForm("ABC", config::Config::HALF_WIDTH);
    manager->SetLastNumberStyle(
        {config::Config::HALF_WIDTH, NumberUtil::NumberString::NUMBER_CIRCLED});
    EXPECT_TRUE(manager->IsStorageDirty());

    // Even when `storage` has no prediction entries, Save() persists
    // CharacterFormManager state.
    EXPECT_TRUE(storage.Save());
    EXPECT_FALSE(manager->IsStorageDirty());
  }

  EXPECT_OK(FileUtil::FileExists(file.path()));

  // Reset in-memory state and reload from disk via UserHistoryStorage.
  manager->ClearHistory();
  EXPECT_EQ(manager->GetConversionCharacterForm("012"),
            config::Config::FULL_WIDTH);
  EXPECT_EQ(manager->GetLastNumberStyle(), std::nullopt);

  {
    UserHistoryStorage storage(file.path());
    storage.Wait();

    EXPECT_EQ(manager->GetConversionCharacterForm("012"),
              config::Config::HALF_WIDTH);
    EXPECT_EQ(manager->GetConversionCharacterForm("ABC"),
              config::Config::HALF_WIDTH);
    const auto number_style = manager->GetLastNumberStyle();
    ASSERT_TRUE(number_style.has_value());
    EXPECT_EQ(number_style->form, config::Config::HALF_WIDTH);
    EXPECT_EQ(number_style->style, NumberUtil::NumberString::NUMBER_CIRCLED);

    // Clearing UserHistoryStorage also clears CharacterFormManager history.
    storage.Clear();
    EXPECT_EQ(manager->GetConversionCharacterForm("012"),
              config::Config::FULL_WIDTH);
    EXPECT_EQ(manager->GetLastNumberStyle(), std::nullopt);
    EXPECT_FALSE(FileUtil::FileExists(file.path()).ok());
  }
}

TEST_F(UserHistoryStorageTest, ClearWhileAsyncLoadAndSaveTest) {
  const TempFile file = testing::MakeTempFileOrDie();
  UserHistoryStorage storage(file.path());
  storage.Wait();

  for (int i = 0; i < 1000; ++i) {
    storage.Learn(MakeEntry(i));
  }
  EXPECT_TRUE(storage.Save());
  EXPECT_OK(FileUtil::FileExists(file.path()));

  // Clear() while AsyncLoad() is in flight must wait for the background task
  // and leave both memory and disk cleared.
  storage.AsyncLoad();
  storage.Clear();
  storage.Wait();
  EXPECT_TRUE(storage.IsEmpty());
  EXPECT_FALSE(FileUtil::FileExists(file.path()).ok());

  // Clear() while AsyncSave() is in flight must wait for the background task
  // and not allow the old snapshot to be written back to disk.
  for (int i = 0; i < 1000; ++i) {
    storage.Learn(MakeEntry(i));
  }
  storage.AsyncSave();
  storage.Clear();
  storage.Wait();
  EXPECT_TRUE(storage.IsEmpty());
  EXPECT_FALSE(FileUtil::FileExists(file.path()).ok());
}

TEST_F(UserHistoryStorageTest, LoadClearsMemoryWhenFileRemovedTest) {
  const TempFile file = testing::MakeTempFileOrDie();
  UserHistoryStorage storage1(file.path());
  storage1.Wait();
  storage1.Learn(MakeEntry(1));
  EXPECT_TRUE(storage1.Save());
  EXPECT_OK(FileUtil::FileExists(file.path()));

  // A second instance loads the saved history from disk.
  UserHistoryStorage storage2(file.path());
  storage2.Wait();
  EXPECT_FALSE(storage2.IsEmpty());

  // Clearing storage1 removes the file on disk.
  storage1.Clear();
  EXPECT_FALSE(FileUtil::FileExists(file.path()).ok());

  // Reloading storage2 when the backing file no longer exists must clear its
  // in-memory cache rather than retaining stale entries.
  storage2.AsyncLoad();
  storage2.Wait();
  EXPECT_TRUE(storage2.IsEmpty());

  // If storage2 has unsaved in-memory entries and Load() fails due to a
  // corrupted storage file, both the in-memory cache and needs_sync_ must be
  // reset so a subsequent Save() does not unlink the backing file.
  storage2.Learn(MakeEntry(2));
  EXPECT_FALSE(storage2.IsEmpty());
  ASSERT_OK(FileUtil::SetContents(file.path(), "corrupted_storage"));
  storage2.AsyncLoad();
  storage2.Wait();
  EXPECT_TRUE(storage2.IsEmpty());
  EXPECT_TRUE(storage2.Save());
  EXPECT_OK(FileUtil::FileExists(file.path()));

  // Likewise, if EncryptedStringStorage succeeds but the decrypted payload is
  // not a valid UserHistory protobuf, Load() must clear the in-memory cache and
  // reset needs_sync_.
  storage2.Learn(MakeEntry(3));
  EXPECT_FALSE(storage2.IsEmpty());
  storage::EncryptedStringStorage encrypted_storage(file.path());
  ASSERT_TRUE(encrypted_storage.Save("invalid_protobuf_payload"));
  storage2.AsyncLoad();
  storage2.Wait();
  EXPECT_TRUE(storage2.IsEmpty());
  EXPECT_TRUE(storage2.Save());
  EXPECT_OK(FileUtil::FileExists(file.path()));
}

// ---- Prediction-only entries (prediction_history.md) ----

namespace {

uint64_t FpOf(int i) {
  return UserHistoryStorage::Fingerprint(absl::StrCat("key", i),
                                         absl::StrCat("value", i));
}

// Observes the span i, filling the entry when one is made.
UserHistoryStorage::Observed ObserveSpan(UserHistoryStorage& storage, int i) {
  UserHistoryStorage::ObserveResult result = storage.Observe(FpOf(i));
  if (result.entry) *result.entry = MakeEntry(i);
  return result.outcome;
}

bool SeenByConversion(const UserHistoryStorage& storage, int i) {
  return static_cast<bool>(storage.conversion_view().Lookup(FpOf(i)));
}
bool SeenByPrediction(const UserHistoryStorage& storage, int i) {
  return static_cast<bool>(storage.prediction_view().Lookup(FpOf(i)));
}

}  // namespace

TEST_F(UserHistoryStorageTest, ObserveAdmitsAtTheSecondSighting) {
  UserHistoryStorage storage;
  storage.Wait();

  // The first sighting is only staged: no entry.
  EXPECT_EQ(ObserveSpan(storage, 1), UserHistoryStorage::Observed::kStaged);
  EXPECT_FALSE(SeenByPrediction(storage, 1));
  EXPECT_TRUE(storage.IsEmpty());
  // The second makes a prediction-only entry: seen by prediction only.
  EXPECT_EQ(ObserveSpan(storage, 1), UserHistoryStorage::Observed::kAdmitted);
  EXPECT_TRUE(SeenByPrediction(storage, 1));
  EXPECT_FALSE(SeenByConversion(storage, 1));
  EXPECT_FALSE(storage.conversion_view().Head());
  EXPECT_FALSE(storage.conversion_view().FindIf(
      [](uint64_t, const Entry&) { return true; }));
  int conversion_count = 0;
  storage.conversion_view().ForEach([&](uint64_t, const Entry&) {
    ++conversion_count;
    return true;
  });
  EXPECT_EQ(conversion_count, 0);
  int prediction_count = 0;
  storage.prediction_view().ForEach([&](uint64_t, const Entry&) {
    ++prediction_count;
    return true;
  });
  EXPECT_EQ(prediction_count, 1);
  // The third refreshes it.
  EXPECT_EQ(ObserveSpan(storage, 1), UserHistoryStorage::Observed::kRefreshed);
}

TEST_F(UserHistoryStorageTest, ObserveNeverTouchesANormalEntry) {
  UserHistoryStorage storage;
  storage.Wait();

  storage.Learn(MakeEntry(1));
  EXPECT_EQ(ObserveSpan(storage, 1), UserHistoryStorage::Observed::kIgnored);
  EXPECT_EQ(ObserveSpan(storage, 1), UserHistoryStorage::Observed::kIgnored);
  EXPECT_TRUE(SeenByConversion(storage, 1));
}

TEST_F(UserHistoryStorageTest, LearnPromotesAPredictionOnlyEntry) {
  UserHistoryStorage storage;
  storage.Wait();

  ObserveSpan(storage, 1);
  ASSERT_EQ(ObserveSpan(storage, 1), UserHistoryStorage::Observed::kAdmitted);
  {
    auto entry = storage.MutableLookup(FpOf(1));
    ASSERT_TRUE(entry);
    entry->set_suggestion_freq(7);
  }
  EXPECT_FALSE(SeenByConversion(storage, 1));
  {
    // The user's choice: the entry is kept, now a normal one.
    auto entry = storage.Learn(FpOf(1));
    ASSERT_TRUE(entry);
    EXPECT_EQ(entry->suggestion_freq(), 7);
  }
  EXPECT_TRUE(SeenByConversion(storage, 1));
  // No way back.
  EXPECT_EQ(ObserveSpan(storage, 1), UserHistoryStorage::Observed::kIgnored);
  EXPECT_TRUE(SeenByConversion(storage, 1));
}

TEST_F(UserHistoryStorageTest, PredictionOnlyEntriesNeverPushOutNormalOnes) {
  UserHistoryStorage storage;
  storage.Wait();

  constexpr int kNormal = UserHistoryStorage::kNormalCacheSize;
  for (int i = 0; i < kNormal; ++i) storage.Learn(MakeEntry(i));
  // More prediction-only entries than their list holds.
  constexpr int kObserved = UserHistoryStorage::kPredictionOnlyCacheSize + 100;
  for (int i = 0; i < kObserved; ++i) {
    const int id = kNormal + i;
    ObserveSpan(storage, id);
    ObserveSpan(storage, id);
  }
  for (int i = 0; i < kNormal; ++i) {
    ASSERT_TRUE(SeenByConversion(storage, i)) << i;
  }
  // The oldest prediction-only ones were pushed out by newer ones.
  EXPECT_FALSE(SeenByPrediction(storage, kNormal));
  EXPECT_TRUE(SeenByPrediction(storage, kNormal + kObserved - 1));
  // Normal entries push out normal ones only.
  storage.Learn(MakeEntry(kNormal + kObserved));
  EXPECT_FALSE(SeenByConversion(storage, 0));
  EXPECT_TRUE(SeenByPrediction(storage, kNormal + kObserved - 1));
}

TEST_F(UserHistoryStorageTest, PurgePredictionOnly) {
  UserHistoryStorage storage;
  storage.Wait();

  auto observe_twice = [&](absl::string_view key, absl::string_view value) {
    for (int i = 0; i < 2; ++i) {
      UserHistoryStorage::ObserveResult r =
          storage.Observe(UserHistoryStorage::Fingerprint(key, value));
      if (r.entry) {
        r.entry->set_key(key);
        r.entry->set_value(value);
      }
    }
  };
  auto seen = [&](absl::string_view key, absl::string_view value) {
    return static_cast<bool>(storage.prediction_view().Lookup(key, value));
  };
  observe_twice("いまから", "今から");   // contains (いま, 今)
  observe_twice("いま", "今");           // is (いま, 今)
  observe_twice("あした", "明日");       // unrelated
  storage.Learn(MakeEntry(1));
  // A staged span: seen once.
  storage.Observe(UserHistoryStorage::Fingerprint("いまは", "今は"));

  storage.PurgePredictionOnly("いま", "今");
  EXPECT_FALSE(seen("いまから", "今から"));
  EXPECT_FALSE(seen("いま", "今"));
  EXPECT_TRUE(seen("あした", "明日"));
  // The staged span containing it stays: it is not (いま, 今) itself.
  EXPECT_EQ(storage.Observe(UserHistoryStorage::Fingerprint("いまは", "今は"))
                .outcome,
            UserHistoryStorage::Observed::kAdmitted);
  // The staged (いま, 今) is forgotten too.
  storage.Observe(UserHistoryStorage::Fingerprint("いま", "今"));
  storage.PurgePredictionOnly("いま", "今");
  EXPECT_EQ(storage.Observe(UserHistoryStorage::Fingerprint("いま", "今"))
                .outcome,
            UserHistoryStorage::Observed::kStaged);
  // Normal entries are not touched.
  EXPECT_TRUE(SeenByConversion(storage, 1));
  storage.Learn(UserHistoryStorage::Fingerprint("いまから", "今から"));
  storage.PurgePredictionOnly("いま", "今");
  EXPECT_TRUE(seen("いまから", "今から"));
}

TEST_F(UserHistoryStorageTest, PredictionOnlyEntriesAndStagingAreSaved) {
  TempFile file(testing::MakeTempFileOrDie());
  {
    UserHistoryStorage storage(file.path());
    storage.Wait();
    storage.Learn(MakeEntry(1));
    ObserveSpan(storage, 2);
    ObserveSpan(storage, 2);   // prediction-only
    ObserveSpan(storage, 3);   // staged
    ASSERT_TRUE(storage.Save());
  }

  UserHistoryStorage storage(file.path());
  storage.Wait();
  EXPECT_TRUE(SeenByConversion(storage, 1));
  EXPECT_TRUE(SeenByPrediction(storage, 2));
  EXPECT_FALSE(SeenByConversion(storage, 2));
  // The bit of the file is not in the memory.
  EXPECT_EQ(storage.prediction_view().Lookup(FpOf(2))->entry_flags(), 0);
  // The staged span is admitted at its second sighting.
  EXPECT_EQ(ObserveSpan(storage, 3), UserHistoryStorage::Observed::kAdmitted);

  // The order is kept: after a round trip the newest is still the newest.
  TempFile file2(testing::MakeTempFileOrDie());
  {
    UserHistoryStorage ordered(file2.path());
    ordered.Wait();
    for (int i = 10; i < 15; ++i) {
      ObserveSpan(ordered, i);
      ObserveSpan(ordered, i);
    }
    ASSERT_TRUE(ordered.Save());
  }
  UserHistoryStorage reloaded(file2.path());
  reloaded.Wait();
  std::vector<uint64_t> order;
  reloaded.prediction_view().ForEach([&](uint64_t fp, const Entry&) {
    order.push_back(fp);
    return true;
  });
  EXPECT_THAT(order, ::testing::ElementsAre(FpOf(14), FpOf(13), FpOf(12),
                                          FpOf(11), FpOf(10)));
}

TEST_F(UserHistoryStorageTest, AFileOverTheCapacitiesKeepsTheNewest) {
  user_history_predictor::UserHistory history;
  constexpr int kNormal = UserHistoryStorage::kNormalCacheSize + 50;
  constexpr int kPredictionOnly = UserHistoryStorage::kPredictionOnlyCacheSize + 50;
  // Oldest first, normal and prediction-only mixed; the marker is the bit 1.
  for (int i = 0; i < kNormal + kPredictionOnly; ++i) {
    Entry* entry = history.add_entries();
    *entry = MakeEntry(i);
    if (i % 5 < 3) entry->set_entry_flags(1 << 1);
  }
  // 60% of them are prediction-only (more than their list holds). A key
  // twice: the normal one wins when it comes second.
  {
    Entry* dup = history.add_entries();
    *dup = MakeEntry(0);
    dup->set_entry_flags(0);
  }
  TempFile file(testing::MakeTempFileOrDie());
  storage::EncryptedStringStorage file_storage(file.path());
  ASSERT_TRUE(file_storage.Save(history.SerializeAsString()));

  UserHistoryStorage storage(file.path());
  storage.Wait();
  int normal = 0, all = 0;
  storage.conversion_view().ForEach([&](uint64_t, const Entry&) {
    ++normal;
    return true;
  });
  storage.prediction_view().ForEach([&](uint64_t, const Entry&) {
    ++all;
    return true;
  });
  EXPECT_EQ(normal, UserHistoryStorage::kNormalCacheSize);
  EXPECT_EQ(all - normal, UserHistoryStorage::kPredictionOnlyCacheSize);
  // The duplicated key is one entry, a normal one.
  EXPECT_TRUE(SeenByConversion(storage, 0));
}


}  // namespace mozc::prediction
