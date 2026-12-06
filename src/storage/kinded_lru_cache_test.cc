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

#include "storage/kinded_lru_cache.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <random>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "testing/gunit.h"

namespace mozc {
namespace storage {
namespace {

using Cache = KindedLruCache<int, int>;

// Misuse is a compile error, not a runtime check.
static_assert(!std::is_copy_constructible_v<Cache>);
static_assert(!std::is_copy_assignable_v<Cache>);
static_assert(std::is_nothrow_move_constructible_v<Cache>);
static_assert(std::is_nothrow_move_assignable_v<Cache>);
// The kind is a scoped enumeration: neither an int nor a bool is a kind.
static_assert(!std::is_convertible_v<int, EntryKind>);
static_assert(!std::is_convertible_v<bool, EntryKind>);
static_assert(!std::is_convertible_v<EntryKind, int>);

std::vector<int> Keys(const Cache& cache, EntryKind kind) {
  std::vector<int> keys;
  cache.ForEach(kind, [&](const int& key, const int&) {
    keys.push_back(key);
    return true;
  });
  return keys;
}

TEST(KindedLruCacheTest, EvictsOnlyTheSameKind) {
  Cache cache({.normal = 3, .prediction_only = 2});
  for (int i = 1; i <= 3; ++i) {
    ASSERT_NE(cache.Insert(i, EntryKind::kNormal), nullptr);
  }
  // Prediction-only inserts never push a normal element out.
  for (int i = 10; i < 20; ++i) {
    ASSERT_NE(cache.Insert(i, EntryKind::kPredictionOnly), nullptr);
  }
  EXPECT_EQ(Keys(cache, EntryKind::kNormal), (std::vector<int>{3, 2, 1}));
  EXPECT_EQ(Keys(cache, EntryKind::kPredictionOnly),
            (std::vector<int>{19, 18}));
  // A normal insert evicts the oldest normal, not a prediction-only one.
  cache.Insert(4, EntryKind::kNormal);
  EXPECT_EQ(Keys(cache, EntryKind::kNormal), (std::vector<int>{4, 3, 2}));
  EXPECT_EQ(Keys(cache, EntryKind::kPredictionOnly),
            (std::vector<int>{19, 18}));
  EXPECT_EQ(cache.size(), 5);
}

TEST(KindedLruCacheTest, PromotionKeepsTheValueAndIsOneWay) {
  Cache cache({.normal = 2, .prediction_only = 2});
  *cache.Insert(1, EntryKind::kPredictionOnly) = 42;
  ASSERT_EQ(cache.KindOf(1), EntryKind::kPredictionOnly);

  int* value = cache.Insert(1, EntryKind::kNormal);
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(*value, 42);
  EXPECT_EQ(cache.KindOf(1), EntryKind::kNormal);
  EXPECT_EQ(cache.size(EntryKind::kPredictionOnly), 0);
  EXPECT_EQ(cache.size(EntryKind::kNormal), 1);

  // No way back.
  EXPECT_EQ(cache.Insert(1, EntryKind::kPredictionOnly), nullptr);
  EXPECT_EQ(cache.KindOf(1), EntryKind::kNormal);
  EXPECT_EQ(cache.size(EntryKind::kPredictionOnly), 0);
}

TEST(KindedLruCacheTest, PromotionIntoAFullNormalListEvictsANormal) {
  Cache cache({.normal = 2, .prediction_only = 2});
  cache.Insert(1, EntryKind::kNormal);
  cache.Insert(2, EntryKind::kNormal);
  cache.Insert(3, EntryKind::kPredictionOnly);
  cache.Insert(3, EntryKind::kNormal);
  EXPECT_EQ(Keys(cache, EntryKind::kNormal), (std::vector<int>{3, 2}));
  EXPECT_EQ(cache.Find(1), nullptr);
  EXPECT_EQ(cache.size(), 2);
}

TEST(KindedLruCacheTest, FindDoesNotChangeTheOrder) {
  Cache cache({.normal = 3, .prediction_only = 3});
  cache.Insert(1, EntryKind::kNormal);
  cache.Insert(2, EntryKind::kNormal);
  EXPECT_NE(cache.Find(1), nullptr);
  EXPECT_NE(cache.MutableFind(1), nullptr);
  EXPECT_EQ(Keys(cache, EntryKind::kNormal), (std::vector<int>{2, 1}));
  EXPECT_EQ(cache.Find(9), nullptr);
}

TEST(KindedLruCacheTest, ErasingInsideForEach) {
  Cache cache({.normal = 5, .prediction_only = 1});
  for (int i = 1; i <= 5; ++i) cache.Insert(i, EntryKind::kNormal);
  cache.ForEach(EntryKind::kNormal, [&](const int& key, const int&) {
    if (key % 2 == 1) cache.Erase(key);
    return true;
  });
  EXPECT_EQ(Keys(cache, EntryKind::kNormal), (std::vector<int>{4, 2}));
}

TEST(KindedLruCacheTest, MoveLeavesAnEmptyCache) {
  Cache cache({.normal = 2, .prediction_only = 2});
  cache.Insert(1, EntryKind::kNormal);
  cache.Insert(2, EntryKind::kPredictionOnly);
  Cache moved(std::move(cache));
  EXPECT_EQ(moved.size(), 2);
  EXPECT_EQ(cache.size(), 0);  // NOLINT(bugprone-use-after-move)
  EXPECT_EQ(cache.size(EntryKind::kNormal), 0);
  cache.Insert(3, EntryKind::kNormal);  // Still usable.
  EXPECT_EQ(Keys(cache, EntryKind::kNormal), (std::vector<int>{3}));
}

TEST(KindedLruCacheTest, ZeroCapacity) {
  Cache cache({.normal = 2, .prediction_only = 0});
  EXPECT_EQ(cache.Insert(1, EntryKind::kPredictionOnly), nullptr);
  EXPECT_NE(cache.Insert(2, EntryKind::kNormal), nullptr);
  EXPECT_EQ(cache.size(), 1);
}

// The reference model: two deques (newest first) with the same rules.
class Model {
 public:
  Model(size_t normal, size_t prediction_only)
      : capacity_{normal, prediction_only} {}

  // Returns false when the real cache must return nullptr.
  bool Insert(int key, EntryKind kind, int* counter) {
    const std::optional<EntryKind> have = KindOf(key);
    if (have && *have != kind) {
      if (kind == EntryKind::kPredictionOnly) return false;
      const int v = value_of_[key];
      Remove(key);
      Push(key, kind, v);
      return true;
    }
    if (have) {
      const int v = value_of_[key];
      Remove(key);
      Push(key, kind, v);
      return true;
    }
    if (capacity_[Index(kind)] == 0) return false;
    Push(key, kind, ++*counter);
    return true;
  }
  void Erase(int key) { Remove(key); }
  void Clear() {
    for (auto& l : lists_) l.clear();
    value_of_.clear();
  }
  std::optional<EntryKind> KindOf(int key) const {
    for (size_t k = 0; k < 2; ++k) {
      for (int x : lists_[k]) {
        if (x == key) return static_cast<EntryKind>(k);
      }
    }
    return std::nullopt;
  }
  std::vector<int> Keys(EntryKind kind) const {
    const auto& l = lists_[Index(kind)];
    return std::vector<int>(l.begin(), l.end());
  }
  int Value(int key) const { return value_of_.at(key); }

 private:
  static size_t Index(EntryKind kind) { return static_cast<size_t>(kind); }
  void Remove(int key) {
    for (auto& l : lists_) {
      for (auto it = l.begin(); it != l.end(); ++it) {
        if (*it == key) {
          l.erase(it);
          value_of_.erase(key);
          return;
        }
      }
    }
  }
  void Push(int key, EntryKind kind, int value) {
    auto& l = lists_[Index(kind)];
    if (l.size() >= capacity_[Index(kind)]) {
      value_of_.erase(l.back());
      l.pop_back();
    }
    l.push_front(key);
    value_of_[key] = value;
  }

  size_t capacity_[2];
  std::deque<int> lists_[2];
  absl::flat_hash_map<int, int> value_of_;
};

// Random operation sequences against the model; the invariants of the
// container are checked after every operation.
TEST(KindedLruCacheTest, RandomOperationsKeepTheInvariants) {
  for (uint32_t seed = 1; seed <= 200; ++seed) {
    std::mt19937 rng(seed);
    const size_t normal = 1 + rng() % 8;
    const size_t prediction_only = 1 + rng() % 12;
    Cache cache({.normal = normal, .prediction_only = prediction_only});
    Model model(normal, prediction_only);
    int counter = 0;
    const int key_range = 4 + static_cast<int>(rng() % 30);

    for (int step = 0; step < 400; ++step) {
      const int key = static_cast<int>(rng() % key_range);
      const std::vector<int> normal_before =
          Keys(cache, EntryKind::kNormal);
      bool prediction_only_insert = false;
      switch (rng() % 10) {
        case 0:
        case 1:
        case 2:
        case 3: {
          const EntryKind kind = (rng() % 2) ? EntryKind::kNormal
                                             : EntryKind::kPredictionOnly;
          prediction_only_insert = (kind == EntryKind::kPredictionOnly);
          int* value = cache.Insert(key, kind);
          const bool inserted = model.Insert(key, kind, &counter);
          ASSERT_EQ(value != nullptr, inserted) << seed << " " << step;
          if (value != nullptr) {
            if (*value == 0) *value = model.Value(key);
            ASSERT_EQ(*value, model.Value(key));
          }
          break;
        }
        case 4:
          ASSERT_EQ(cache.Erase(key), model.KindOf(key).has_value());
          model.Erase(key);
          break;
        case 5:
          if (rng() % 20 == 0) {
            cache.Clear();
            model.Clear();
          }
          break;
        case 6: {
          Cache moved(std::move(cache));
          cache = std::move(moved);
          break;
        }
        default: {
          // Lookups do not change the order.
          const int* value = cache.Find(key);
          ASSERT_EQ(value != nullptr, model.KindOf(key).has_value());
          ASSERT_EQ(cache.KindOf(key), model.KindOf(key));
          break;
        }
      }

      // (a) Unique keys, the same lists and order as the model.
      absl::flat_hash_set<int> seen;
      for (EntryKind kind : {EntryKind::kNormal, EntryKind::kPredictionOnly}) {
        const std::vector<int> keys = Keys(cache, kind);
        ASSERT_EQ(keys, model.Keys(kind)) << seed << " " << step;
        for (int k : keys) ASSERT_TRUE(seen.insert(k).second);
        // (b) Counts and capacities.
        ASSERT_EQ(cache.size(kind), keys.size());
        ASSERT_LE(cache.size(kind), cache.capacity(kind));
      }
      ASSERT_EQ(cache.size(), seen.size());
      // (c) A prediction-only insert never changes the normal list, except
      // that a key already normal stays untouched.
      if (prediction_only_insert) {
        ASSERT_EQ(Keys(cache, EntryKind::kNormal), normal_before)
            << seed << " " << step;
      }
    }
  }
}

}  // namespace
}  // namespace storage
}  // namespace mozc
