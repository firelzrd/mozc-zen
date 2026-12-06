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

#ifndef MOZC_PREDICTION_USER_HISTORY_STORAGE_H_
#define MOZC_PREDICTION_USER_HISTORY_STORAGE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "absl/types/span.h"
#include "base/thread.h"
#include "prediction/user_history_predictor.pb.h"
#include "storage/encrypted_string_storage.h"
#include "storage/kinded_lru_cache.h"
#include "storage/lru_cache.h"

// TODO(taku): Better to change the namespace instead of prediction.
namespace mozc::prediction {

class UserHistoryStorage;

namespace internal {

// Snapshot<T> is a smart pointer with unique lock.
// unique lock (RAII-based lock) is passed (moved) in the
// constructor so that the lock is released in detractor.
// `T` is managed by other module that holds the mutex.
// Snapshot<T> guarantees the thread-safe access to T.
template <class T>
class Snapshot {
 public:
  Snapshot() = delete;
  Snapshot(Snapshot&&) = default;
  Snapshot& operator=(Snapshot&&) = default;
  Snapshot(const Snapshot&) = delete;
  Snapshot& operator=(const Snapshot&) = delete;

  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  T& operator*() const { return *ptr_; }
  operator bool() const { return static_cast<bool>(ptr_); }

 private:
  friend class prediction::UserHistoryStorage;
  // `lock` must be moved so that we can release the lock in destructor.
  Snapshot(T* ptr, std::unique_lock<RecursiveMutex>&& lock)
      : ptr_(ptr), lock_(std::move(lock)) {}

  T* ptr_ = nullptr;
  std::unique_lock<RecursiveMutex> lock_;
};

}  // namespace internal

// UserHistoryStorage is a class that encapsulates lookup, insertion, and
// deletion of user history, as well as serialization to disk. All methods
// are thread-safe. This class is introduced to abstract and hide
// the storage implementation.
//
// Lookup method returns the Snapshot<Entry> that holds the scoped recursive
// mutex lock managed by UserHistoryStorage instance. The exclusive
// access on the same thread is guaranteed while `snapshot` is alive. Release
// `snapshot` when not necessary.
//
//  auto snapshot = storage.Lookup(fp);
//  LOG(INFO) << snapshot->key() << "\t" << snapshot->value();
//
class UserHistoryStorage {
 public:
  // Loads/stores the dict from/to `filename`.
  explicit UserHistoryStorage(absl::string_view filename);

  // Uses the default history filename.
  UserHistoryStorage();

  ~UserHistoryStorage();

  using Entry = user_history_predictor::UserHistory::Entry;

  // The sizes of the lists and of the staging table. All of them are decimal
  // on purpose. Typically memory/storage footprint is the size * 70 bytes.
  // Normal entries: what the user chose.
  static constexpr size_t kNormalCacheSize = 10000;
  // Prediction-only entries: text the model wrote and the user committed
  // unchanged; shown by prediction only (prediction_history.md §2.6).
  static constexpr size_t kPredictionOnlyCacheSize = 15000;
  // Fingerprints of spans seen once, waiting for a second sighting.
  static constexpr size_t kStagingTableSize = 50000;

  using EntrySnapshot = internal::Snapshot<Entry>;
  using ConstEntrySnapshot = internal::Snapshot<const Entry>;
  using UniqueLock = std::unique_lock<RecursiveMutex>;

  // Non-blocking version of Save.
  void AsyncSave();

  // Non-blocking version of Load.
  void AsyncLoad();

  // Waits until the syncer finishes.
  void Wait() const;

  // Clears the storage and internal data.
  // This method is blocking.
  void Clear();

  // Returns true if the syncer is running.
  bool IsSyncerRunning() const;

  // Returns true if the syncer is in the critical section.
  // The Syncer handles both file IO and memory IO. The latter memory IO is the
  // actual critical section, where exclusive operation is necessary. If a
  // thread is inside the critical section, all other methods are blocked. This
  // method allows to prevent unintentional blocking.
  bool IsSyncerInCriticalSection() const;

  // Returns a unique lock object for RAII-based locking.
  // Example:
  // {
  //   auto lock = AcquireUniqueLock();
  //   for (...) { auto snapshot = Lookup(...); }
  // }
  //
  // By explicitly acquiring the lock initially, the Mutex lock inside
  // the for-loop is skipped due to the recursive call, resulting in better
  // performance on the same thread.
  UniqueLock AcquireUniqueLock() const;

  // Loads the user history from the local disk. This method is blocking.
  bool Load();

  // Saves the user history to the local disk. This method is blocking.
  bool Save();

  // ---- Reading: two views of the history (see prediction_history.md) ----
  //
  // The history has entries of two kinds (storage::EntryKind): normal entries
  // (what the user chose) and prediction-only entries (text the model wrote
  // and the user committed unchanged). The kind is not an attribute of Entry
  // but of the list the entry is in. Reads go through a view, which fixes
  // what the caller can see:
  //
  //  * ConversionView sees the normal entries only. Every function of the
  //    conversion path takes it, so prediction-only entries are unreachable
  //    from there (a compile error, not a runtime check).
  //  * PredictionView sees both. It is taken only by the prediction path.
  //    Its normal() is a ConversionView; there is no way back.

  // Normal entries only.
  class ConversionView {
   public:
    // Looks up the immutable entry associated with `fp`.
    // LRU order is not updated.
    ConstEntrySnapshot Lookup(uint64_t fp) const;

    // Finds the entry with linear search in LRU order. Only top `size`
    // elements are searched. When the size is -1 (default) search all.
    ConstEntrySnapshot FindIf(
        absl::FunctionRef<bool(uint64_t, const Entry&)> func,
        int size = -1) const;

    // Iterates the entries in LRU order. When `func` returns false, stops.
    void ForEach(absl::FunctionRef<bool(uint64_t, const Entry&)> func) const;

    // Returns the LRU-head entry.
    ConstEntrySnapshot Head() const;

    // Returns the head->next entry.
    ConstEntrySnapshot HeadNext() const;

    // Returns null entry.
    // Useful to initialize snapshot with null variable.
    ConstEntrySnapshot NullEntry() const;

    // Returns true if there is no normal entry.
    bool IsEmpty() const;

    // Accepts arbitrary `args`. Fingerprint(args) must be defined.
    template <typename... Args>
    ConstEntrySnapshot Lookup(Args&&... args) const {
      return Lookup(Fingerprint(std::forward<Args>(args)...));
    }

   private:
    friend class UserHistoryStorage;
    friend class ChainView;
    explicit ConversionView(const UserHistoryStorage* absl_nonnull storage)
        : storage_(storage) {}
    const UserHistoryStorage* absl_nonnull storage_;
  };

  // Normal and prediction-only entries.
  class PredictionView {
   public:
    // The normal entries first, then the prediction-only ones, each in LRU
    // order. When `func` returns false, stops.
    void ForEach(absl::FunctionRef<bool(uint64_t, const Entry&)> func) const;

    // Only the prediction-only entries, in LRU order. When `func` returns
    // false, stops.
    void ForEachPredictionOnly(
        absl::FunctionRef<bool(uint64_t, const Entry&)> func) const;

    // Looks up in both kinds. LRU order is not updated.
    ConstEntrySnapshot Lookup(uint64_t fp) const;

    // Accepts arbitrary `args`. Fingerprint(args) must be defined.
    template <typename... Args>
    ConstEntrySnapshot Lookup(Args&&... args) const {
      return Lookup(Fingerprint(std::forward<Args>(args)...));
    }

    // The view of the normal entries only.
    ConversionView normal() const { return ConversionView(storage_); }

   private:
    friend class UserHistoryStorage;
    friend class ChainView;
    explicit PredictionView(const UserHistoryStorage* absl_nonnull storage)
        : storage_(storage) {}
    const UserHistoryStorage* absl_nonnull storage_;
  };

  // The view that follows the links (Entry::next_entry_fps) from one entry to
  // the next. Made from a ConversionView it sees the normal entries only, so
  // a link to a prediction-only entry is a dead end for conversion; made from
  // a PredictionView it sees both kinds. As there is no way from a
  // ConversionView to a PredictionView, code that holds only a ConversionView
  // cannot follow a link into the prediction-only entries.
  class ChainView {
   public:
    // Implicit on purpose: the functions that follow links take a ChainView
    // and the conversion path passes its ConversionView.
    ChainView(const ConversionView& view)  // NOLINT(runtime/explicit)
        : storage_(view.storage_), normal_only_(true) {}
    ChainView(const PredictionView& view)  // NOLINT(runtime/explicit)
        : storage_(view.storage_), normal_only_(false) {}

    // The entry of `fp` if this view sees it. LRU order is not updated.
    ConstEntrySnapshot Lookup(uint64_t fp) const {
      return storage_->LookupInternal(fp, normal_only_);
    }

    // Accepts arbitrary `args`. Fingerprint(args) must be defined.
    template <typename... Args>
    ConstEntrySnapshot Lookup(Args&&... args) const {
      return Lookup(Fingerprint(std::forward<Args>(args)...));
    }

    // Returns true if `fp` is a prediction-only entry that this view sees.
    bool IsPredictionOnly(uint64_t fp) const {
      return !normal_only_ && storage_->IsPredictionOnlyEntry(fp);
    }

   private:
    const UserHistoryStorage* absl_nonnull storage_;
    bool normal_only_;
  };

  ConversionView conversion_view() const { return ConversionView(this); }
  PredictionView prediction_view() const { return PredictionView(this); }

  // ---- Writing ----

  // Learns the entry associated with `fp` as a normal entry (a user's choice):
  // inserts it or updates it, and makes it the LRU head. Returns the entry to
  // fill in. A prediction-only entry with the same `fp` is promoted (its
  // content is kept).
  EntrySnapshot Learn(uint64_t fp) const;

  // Learns `entry` as a normal entry. Updates the LRU order.
  void Learn(Entry entry) const;

  // What Observe() did.
  enum class Observed {
    // The first sighting: only the fingerprint is remembered (the staging
    // table); there is no entry.
    kStaged,
    // The second sighting: a prediction-only entry was made, to fill in.
    kAdmitted,
    // A prediction-only entry that exists, to update.
    kRefreshed,
    // A normal entry exists: nothing changes, there is no entry.
    kIgnored,
  };
  struct ObserveResult {
    Observed outcome;
    // Null for kStaged and kIgnored.
    EntrySnapshot entry;
  };

  // Observes the span `fp` that the model wrote and the user committed
  // unchanged (not the user's choice): it is remembered for prediction only.
  // A span seen once is only staged; it becomes a prediction-only entry at
  // the second sighting. A normal entry is never touched, and never
  // demoted. The prediction-only entries never push out a normal one (each
  // kind has its own list).
  ObserveResult Observe(uint64_t fp) const;

  // Forgets that `fp` was staged (the commit that staged it was reverted).
  void Unstage(uint64_t fp) const;

  // A correction of `surface` (what the model wrote) for `reading`: the
  // prediction-only entries whose reading contains `reading` and whose
  // surface contains `surface` are erased, and so is the staged
  // fingerprint of (reading, surface). Normal entries are not touched.
  void PurgePredictionOnly(absl::string_view reading,
                           absl::string_view surface) const;

  // Returns true if `fp` is a prediction-only entry. For the writers that
  // decide where a link may be made: a normal entry never links to a
  // prediction-only one (it would take a place of a link that conversion
  // follows).
  bool IsPredictionOnlyEntry(uint64_t fp) const;

  // Returns true if `fp` exists in the storage, in any kind.
  bool Contains(uint64_t fp) const;

  // Lookup the mutable entry associated with `fp`, in any kind.
  // LRU order is not updated.
  EntrySnapshot MutableLookup(uint64_t fp) const;

  // Iterates all the entries of any kind, with mutable entries. For
  // maintenance of the whole history (e.g. deleting a candidate).
  void ForEachMutable(absl::FunctionRef<bool(uint64_t, Entry&)> func);

  // Defines the wrapper of Contains/MutableLookup that accept arbitrary
  // `args`. Fingerprint(args) must be defined.
#define DEFINE_FP_WRAPPER(Method, RetType)                   \
  template <typename... Args>                                \
  inline RetType Method(Args&&... args) const {              \
    return Method(Fingerprint(std::forward<Args>(args)...)); \
  }

  DEFINE_FP_WRAPPER(Contains, bool);
  DEFINE_FP_WRAPPER(MutableLookup, EntrySnapshot);

#undef DEFINE_FP_WRAPPER

  // Erases `fps` from the storage, from any kind.
  void Erase(absl::Span<const uint64_t> fps) const;

  // Returns true if the storage has no entry of any kind.
  bool IsEmpty() const;

  // Returns fingerprints from various object.
  static uint64_t Fingerprint(absl::string_view key, absl::string_view value);
  static uint64_t Fingerprint(const Entry& entry);

 private:
  friend class UserHistoryStorageTestPeer;

  const std::string& filename() const { return filename_; }

  bool Load(user_history_predictor::UserHistory&& proto);

  // Migrate old 32bit Fingerprint to 64bit Fingerprint.
  static uint32_t FingerprintDepereated(absl::string_view key,
                                        absl::string_view value);

  static void MigrateNextEntries(
      user_history_predictor::UserHistory* absl_nonnull proto);

  using DicCache = storage::KindedLruCache<uint64_t, Entry>;
  using StagingTable = storage::LruCache<uint64_t, bool>;

  // The reads of the views. `normal_only` limits them to the normal entries.
  ConstEntrySnapshot LookupInternal(uint64_t fp, bool normal_only) const;
  void ForEachInternal(
      bool normal_only,
      absl::FunctionRef<bool(uint64_t, const Entry&)> func) const;
  ConstEntrySnapshot FindIfNormal(
      absl::FunctionRef<bool(uint64_t, const Entry&)> func, int size) const;
  // The `index`-th (0 is the head) normal entry, or null.
  ConstEntrySnapshot NormalAt(size_t index) const;

  // Sets true if the internal data must be synced.
  mutable std::atomic<bool> needs_sync_ = false;

  // Sets true to cancel the syncer threads.
  std::atomic<bool> canceled_ = false;

  mutable TaskManager task_manager_;

  mutable RecursiveMutex mutex_;
  mutable std::unique_ptr<DicCache> dic_;
  mutable std::unique_ptr<StagingTable> staging_;

  const std::string filename_;
};
}  // namespace mozc::prediction

#endif  // MOZC_PREDICTION_USER_HISTORY_STORAGE_H_
