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

#ifndef MOZC_STORAGE_KINDED_LRU_CACHE_H_
#define MOZC_STORAGE_KINDED_LRU_CACHE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"

namespace mozc {
namespace storage {

// The kinds of entries of KindedLruCache. Each kind has its own LRU list and
// its own capacity.
enum class EntryKind : uint8_t {
  kNormal = 0,
  kPredictionOnly = 1,
};

// An LRU cache with one key space and one LRU list per EntryKind.
//
// * A key is in at most one list: the table is one hash map.
// * Each list has its own capacity. A new key evicts only the oldest element
//   of the list of its own kind, so inserting one kind never pushes out
//   another kind.
// * A kPredictionOnly element becomes kNormal by Insert(key,
//   kNormal) ("promotion", the value is kept); there is no way back.
//
// The nodes, the lists and the table are private: these invariants are
// maintained only in this class.
template <typename Key, typename Value>
class KindedLruCache {
 public:
  struct Capacities {
    size_t normal = 0;
    size_t prediction_only = 0;
  };

  explicit KindedLruCache(Capacities capacities);
  KindedLruCache(const KindedLruCache&) = delete;
  KindedLruCache& operator=(const KindedLruCache&) = delete;
  // The moved-from cache is empty (with the same capacities).
  KindedLruCache(KindedLruCache&& other) noexcept
      : table_(std::move(other.table_)), lists_(other.lists_) {
    other.Reset();
  }
  KindedLruCache& operator=(KindedLruCache&& other) noexcept {
    if (this != &other) {
      table_ = std::move(other.table_);
      lists_ = other.lists_;
      other.Reset();
    }
    return *this;
  }
  ~KindedLruCache() = default;

  // Puts `key` at the head of the list of `kind` and returns its value. A new
  // key has a default-constructed value, and evicts the oldest element of the
  // list of `kind` if that list is full. An existing key keeps its value:
  //   same kind                         : moved to the head.
  //   kPredictionOnly -> kNormal request: promoted to the head of kNormal.
  //   kNormal -> kPredictionOnly request: nothing changes, returns nullptr.
  // Returns nullptr also when the capacity of `kind` is 0.
  // The pointer is valid until the key is erased or evicted.
  Value* absl_nullable Insert(const Key& key, EntryKind kind);

  // Lookups do not change the LRU order.
  const Value* absl_nullable Find(const Key& key) const;
  Value* absl_nullable MutableFind(const Key& key);
  std::optional<EntryKind> KindOf(const Key& key) const;

  // Returns true if `key` was in the cache.
  bool Erase(const Key& key);
  void Clear();

  size_t size() const { return table_.size(); }
  size_t size(EntryKind kind) const { return list(kind).size; }
  size_t capacity(EntryKind kind) const { return list(kind).capacity; }

  // Calls `func` for the elements of the list of `kind`, from the newest to
  // the oldest, until it returns false. `func` may Erase the element it is
  // called with.
  void ForEach(EntryKind kind,
               absl::FunctionRef<bool(const Key&, const Value&)> func) const;
  // The same with mutable values.
  void ForEachMutable(EntryKind kind,
                      absl::FunctionRef<bool(const Key&, Value&)> func);

 private:
  struct Node {
    Node* absl_nullable next = nullptr;  // towards older
    Node* absl_nullable prev = nullptr;  // towards newer
    EntryKind kind = EntryKind::kNormal;
    Key key;
    Value value;
  };
  struct List {
    Node* absl_nullable head = nullptr;  // newest
    Node* absl_nullable tail = nullptr;  // oldest
    size_t size = 0;
    size_t capacity = 0;
  };

  List& list(EntryKind kind) { return lists_[static_cast<size_t>(kind)]; }
  const List& list(EntryKind kind) const {
    return lists_[static_cast<size_t>(kind)];
  }

  // Empties the table and the lists, keeping the capacities.
  void Reset();
  void Unlink(Node* absl_nonnull node);
  void PushHead(Node* absl_nonnull node);
  // Evicts the oldest element of `kind` if the list is full.
  void MakeRoom(EntryKind kind);

  absl::flat_hash_map<Key, std::unique_ptr<Node>> table_;
  std::array<List, 2> lists_;
};

template <typename Key, typename Value>
KindedLruCache<Key, Value>::KindedLruCache(Capacities capacities) {
  list(EntryKind::kNormal).capacity = capacities.normal;
  list(EntryKind::kPredictionOnly).capacity = capacities.prediction_only;
}

template <typename Key, typename Value>
void KindedLruCache<Key, Value>::Unlink(Node* absl_nonnull node) {
  List& l = list(node->kind);
  if (node->prev != nullptr) {
    node->prev->next = node->next;
  } else {
    l.head = node->next;
  }
  if (node->next != nullptr) {
    node->next->prev = node->prev;
  } else {
    l.tail = node->prev;
  }
  node->prev = node->next = nullptr;
  --l.size;
}

template <typename Key, typename Value>
void KindedLruCache<Key, Value>::PushHead(Node* absl_nonnull node) {
  List& l = list(node->kind);
  node->prev = nullptr;
  node->next = l.head;
  if (l.head != nullptr) {
    l.head->prev = node;
  } else {
    l.tail = node;
  }
  l.head = node;
  ++l.size;
}

template <typename Key, typename Value>
void KindedLruCache<Key, Value>::MakeRoom(EntryKind kind) {
  List& l = list(kind);
  if (l.size < l.capacity || l.tail == nullptr) return;
  Node* oldest = l.tail;
  Unlink(oldest);
  table_.erase(oldest->key);  // Frees `oldest`.
}

template <typename Key, typename Value>
Value* absl_nullable KindedLruCache<Key, Value>::Insert(const Key& key,
                                                        EntryKind kind) {
  if (auto it = table_.find(key); it != table_.end()) {
    Node* node = it->second.get();
    if (node->kind == kind) {
      Unlink(node);
      PushHead(node);
      return &node->value;
    }
    if (kind == EntryKind::kPredictionOnly) return nullptr;
    // Promotion. `node` is out of its list before the room is made, so it is
    // not a candidate of the eviction.
    Unlink(node);
    if (list(EntryKind::kNormal).capacity == 0) {
      table_.erase(it);
      return nullptr;
    }
    MakeRoom(EntryKind::kNormal);
    node->kind = EntryKind::kNormal;
    PushHead(node);
    return &node->value;
  }
  if (list(kind).capacity == 0) return nullptr;
  MakeRoom(kind);
  auto node = std::make_unique<Node>();
  node->kind = kind;
  node->key = key;
  Node* raw = node.get();
  table_.emplace(key, std::move(node));
  PushHead(raw);
  return &raw->value;
}

template <typename Key, typename Value>
const Value* absl_nullable KindedLruCache<Key, Value>::Find(
    const Key& key) const {
  const auto it = table_.find(key);
  return it == table_.end() ? nullptr : &it->second->value;
}

template <typename Key, typename Value>
Value* absl_nullable KindedLruCache<Key, Value>::MutableFind(const Key& key) {
  const auto it = table_.find(key);
  return it == table_.end() ? nullptr : &it->second->value;
}

template <typename Key, typename Value>
std::optional<EntryKind> KindedLruCache<Key, Value>::KindOf(
    const Key& key) const {
  const auto it = table_.find(key);
  if (it == table_.end()) return std::nullopt;
  return it->second->kind;
}

template <typename Key, typename Value>
bool KindedLruCache<Key, Value>::Erase(const Key& key) {
  const auto it = table_.find(key);
  if (it == table_.end()) return false;
  Unlink(it->second.get());
  table_.erase(it);
  return true;
}

template <typename Key, typename Value>
void KindedLruCache<Key, Value>::Reset() {
  table_.clear();
  for (List& l : lists_) {
    l.head = l.tail = nullptr;
    l.size = 0;
  }
}

template <typename Key, typename Value>
void KindedLruCache<Key, Value>::Clear() {
  Reset();
}

template <typename Key, typename Value>
void KindedLruCache<Key, Value>::ForEach(
    EntryKind kind,
    absl::FunctionRef<bool(const Key&, const Value&)> func) const {
  for (const Node* node = list(kind).head; node != nullptr;) {
    const Node* next = node->next;  // `func` may erase `node`.
    if (!func(node->key, node->value)) return;
    node = next;
  }
}

template <typename Key, typename Value>
void KindedLruCache<Key, Value>::ForEachMutable(
    EntryKind kind, absl::FunctionRef<bool(const Key&, Value&)> func) {
  for (Node* node = list(kind).head; node != nullptr;) {
    Node* next = node->next;
    if (!func(node->key, node->value)) return;
    node = next;
  }
}

}  // namespace storage
}  // namespace mozc

#endif  // MOZC_STORAGE_KINDED_LRU_CACHE_H_
