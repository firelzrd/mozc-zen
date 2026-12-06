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

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/config_file_stream.h"
#include "base/file_util.h"
#include "base/hash.h"
#include "base/port.h"
#include "base/util.h"
#include "config/character_form_manager.h"
#include "prediction/user_history_predictor.pb.h"
#include "storage/encrypted_string_storage.h"
#include "storage/kinded_lru_cache.h"

namespace mozc::prediction {

namespace {

// Uses '\t' as a key/value delimiter
constexpr absl::string_view kDelimiter = "\t";

storage::KindedLruCache<uint64_t, user_history_predictor::UserHistory::Entry>::
    Capacities
    CacheCapacities() {
  return {.normal = UserHistoryStorage::kNormalCacheSize,
          .prediction_only = UserHistoryStorage::kPredictionOnlyCacheSize};
}

// The bit of Entry.entry_flags that marks a prediction-only entry in the file.
// Only Save and Load know it (it is not in the memory): the kind of an entry
// is the list it is in. 1 << 0 is ENTRY_FLAG_LEFT_NUMBER of the predictor.
constexpr uint32_t kFilePredictionOnlyFlag = 1u << 1;

// File name for the history
constexpr absl::string_view kFileName =
    port::IsWindows() ? "user://history.db" : "user://.history.db";
}  // namespace

UserHistoryStorage::UserHistoryStorage(absl::string_view filename)
    : dic_(std::make_unique<DicCache>(CacheCapacities())),
      staging_(std::make_unique<StagingTable>(kStagingTableSize)),
      filename_(filename) {
  AsyncLoad();
}

UserHistoryStorage::UserHistoryStorage()
    : UserHistoryStorage::UserHistoryStorage(
          ConfigFileStream::GetFileName(kFileName)) {}

UserHistoryStorage::~UserHistoryStorage() {
  if (IsSyncerRunning()) {
    // Stops the loading thread immediately.
    canceled_ = true;
    Wait();
  }

  // Call Saves() just in case as the internal data may be updated while syncer
  // thread is running.
  Save();
}

void UserHistoryStorage::Wait() const { task_manager_.Wait(); }

bool UserHistoryStorage::IsSyncerRunning() const {
  return task_manager_.IsRunning();
}

bool UserHistoryStorage::IsSyncerInCriticalSection() const {
  // syncer is running, and mutex is owned by syncer thread.
  return !mutex_.owns_lock() && task_manager_.IsRunning();
}

void UserHistoryStorage::AsyncSave() {
  if ((needs_sync_ || config::CharacterFormManager::GetCharacterFormManager()
                          ->IsStorageDirty()) &&
      !IsSyncerRunning()) {
    task_manager_.Schedule([this] { Save(); });
  }
}

void UserHistoryStorage::AsyncLoad() {
  if (!IsSyncerRunning()) {
    task_manager_.Schedule([this] { Load(); });
  }
}

void UserHistoryStorage::Clear() {
  canceled_ = true;
  Wait();
  canceled_ = false;
  auto lock = AcquireUniqueLock();
  dic_ = std::make_unique<DicCache>(CacheCapacities());
  staging_ = std::make_unique<StagingTable>(kStagingTableSize);
  config::CharacterFormManager::GetCharacterFormManager()->ClearHistory();
  needs_sync_ = true;
  Save();
}

bool UserHistoryStorage::Load() {
  storage::EncryptedStringStorage storage(filename());

  std::string input;
  if (!storage.Load(&input)) {
    auto lock = AcquireUniqueLock();
    dic_->Clear();
    staging_->Clear();
    needs_sync_ = false;
    LOG(ERROR) << "Can't load user history data.";
    return false;
  }

  user_history_predictor::UserHistory proto;
  if (!proto.ParseFromString(input)) {
    auto lock = AcquireUniqueLock();
    dic_->Clear();
    staging_->Clear();
    needs_sync_ = false;
    LOG(ERROR) << "ParseFromString failed. message looks broken";
    return false;
  }

  MigrateNextEntries(&proto);

  return Load(std::move(proto));
}

bool UserHistoryStorage::Load(user_history_predictor::UserHistory&& proto) {
  // Enters syncer's critical section.
  auto lock = AcquireUniqueLock();

  dic_->Clear();
  staging_->Clear();

  // 1) After loading `dic_` no need to sync.
  // 2) When AsyncLoad is canceled, `dic_` has incomplete data,
  //    so must not be synced.
  needs_sync_ = false;

  for (Entry& entry : *proto.mutable_entries()) {
    if (canceled_) {
      LOG(ERROR) << "Loading thread is canceled";
      return false;
    }

    if (entry.value().empty() || entry.key().empty()) {
      continue;
    }
    // Workaround for b/116826494: Some garbled characters are suggested
    // from user history. This filters such entries.
    if (!Util::IsValidUtf8(entry.value())) {
      LOG(ERROR) << "Invalid UTF8 found in user history: "
                 << absl::BytesToHexString(entry.value());
      continue;
    }
    // conversion_freq is migrated to suggestion_freq.
    entry.set_suggestion_freq(
        std::max(entry.suggestion_freq(), entry.conversion_freq_deprecated()));
    entry.clear_conversion_freq_deprecated();
    // Avoid std::move() is called before Fingerprint.

    const uint64_t fp = Fingerprint(entry);
    const bool prediction_only =
        (entry.entry_flags() & kFilePredictionOnlyFlag) != 0;
    entry.set_entry_flags(entry.entry_flags() & ~kFilePredictionOnlyFlag);
    // The lists have their own capacities: a file with more than they hold
    // keeps the newest (the file is oldest first), whichever kind.
    // A key twice in the file is one entry, the normal one if any.
    const storage::EntryKind kind = prediction_only
                                        ? storage::EntryKind::kPredictionOnly
                                        : storage::EntryKind::kNormal;
    if (Entry* slot = dic_->Insert(fp, kind)) *slot = std::move(entry);
  }
  for (const uint64_t fp : proto.staging_fps()) {
    if (!dic_->Find(fp)) staging_->Insert(fp, true);
  }

  config::CharacterFormManager::GetCharacterFormManager()->LoadStorage(proto);

  return true;
}

bool UserHistoryStorage::Save() {
  auto* character_form_manager =
      config::CharacterFormManager::GetCharacterFormManager();
  if (!needs_sync_ && !character_form_manager->IsStorageDirty()) {
    return true;
  }

  user_history_predictor::UserHistory proto;
  {
    // Enters syncer's critical section.
    auto lock = AcquireUniqueLock();

    proto.mutable_entries()->Reserve(dic_->size());

    // Newest first here; reversed below (oldest first in the file).
    dic_->ForEach(storage::EntryKind::kNormal,
                  [&](const uint64_t, const Entry& entry) {
                    *proto.add_entries() = entry;
                    return true;
                  });
    dic_->ForEach(
        storage::EntryKind::kPredictionOnly,
        [&](const uint64_t, const Entry& entry) {
          Entry* written = proto.add_entries();
          *written = entry;
          written->set_entry_flags(written->entry_flags() |
                                   kFilePredictionOnlyFlag);
          return true;
        });
    for (const auto& element : *staging_) {
      proto.add_staging_fps(element.key);
    }

    character_form_manager->SaveStorage(&proto);
  }

  // Reverse the contents to keep the LRU order when loading.
  absl::c_reverse(*proto.mutable_entries());
  absl::c_reverse(*proto.mutable_staging_fps());

  std::string output;
  if (!proto.AppendToString(&output)) {
    LOG(ERROR) << "AppendToString failed";
    return false;
  }

  // Remove the storage file when proto is empty because
  // storing empty file causes an error.
  if (output.empty()) {
    FileUtil::UnlinkIfExists(filename()).IgnoreError();
    needs_sync_ = false;
    return true;
  }

  storage::EncryptedStringStorage storage(filename());
  if (!storage.Save(output)) {
    LOG(ERROR) << "Can't save user history data.";
    return false;
  }

  needs_sync_ = false;

  return true;
}

UserHistoryStorage::UniqueLock UserHistoryStorage::AcquireUniqueLock() const {
  return UniqueLock(mutex_);
}

void UserHistoryStorage::ForEachMutable(
    absl::FunctionRef<bool(uint64_t fp, Entry& entry)> func) {
  auto lock = AcquireUniqueLock();

  for (const storage::EntryKind kind :
       {storage::EntryKind::kNormal, storage::EntryKind::kPredictionOnly}) {
    bool go_on = true;
    dic_->ForEachMutable(kind, [&](const uint64_t fp, Entry& entry) {
      go_on = func(fp, entry);
      return go_on;
    });
    if (!go_on) break;
  }
}

UserHistoryStorage::EntrySnapshot UserHistoryStorage::Learn(
    uint64_t fp) const {
  auto lock = AcquireUniqueLock();
  needs_sync_ = true;

  Entry* entry = dic_->Insert(fp, storage::EntryKind::kNormal);
  return EntrySnapshot(entry, std::move(lock));
}

void UserHistoryStorage::Learn(Entry entry) const {
  const uint64_t fp = Fingerprint(entry);

  auto lock = AcquireUniqueLock();
  needs_sync_ = true;
  if (Entry* slot = dic_->Insert(fp, storage::EntryKind::kNormal)) {
    *slot = std::move(entry);
  }
}

bool UserHistoryStorage::Contains(uint64_t fp) const {
  auto lock = AcquireUniqueLock();
  return dic_->Find(fp) != nullptr;
}

UserHistoryStorage::EntrySnapshot UserHistoryStorage::MutableLookup(
    uint64_t fp) const {
  auto lock = AcquireUniqueLock();
  needs_sync_ = true;
  return EntrySnapshot(dic_->MutableFind(fp), std::move(lock));
}

UserHistoryStorage::ObserveResult UserHistoryStorage::Observe(
    uint64_t fp) const {
  auto lock = AcquireUniqueLock();

  const std::optional<storage::EntryKind> kind = dic_->KindOf(fp);
  if (kind == storage::EntryKind::kNormal) {
    return {Observed::kIgnored, EntrySnapshot(nullptr, std::move(lock))};
  }
  needs_sync_ = true;
  if (kind == storage::EntryKind::kPredictionOnly) {
    Entry* entry = dic_->Insert(fp, storage::EntryKind::kPredictionOnly);
    return {Observed::kRefreshed, EntrySnapshot(entry, std::move(lock))};
  }
  if (staging_->Erase(fp)) {
    Entry* entry = dic_->Insert(fp, storage::EntryKind::kPredictionOnly);
    return {Observed::kAdmitted, EntrySnapshot(entry, std::move(lock))};
  }
  staging_->Insert(fp, true);
  return {Observed::kStaged, EntrySnapshot(nullptr, std::move(lock))};
}

void UserHistoryStorage::Unstage(uint64_t fp) const {
  auto lock = AcquireUniqueLock();
  if (staging_->Erase(fp)) needs_sync_ = true;
}

void UserHistoryStorage::PurgePredictionOnly(
    absl::string_view reading, absl::string_view surface) const {
  if (reading.empty() || surface.empty()) return;
  auto lock = AcquireUniqueLock();

  std::vector<uint64_t> purge;
  dic_->ForEach(storage::EntryKind::kPredictionOnly,
                [&](const uint64_t fp, const Entry& entry) {
                  if (entry.key().find(reading) != std::string::npos &&
                      entry.value().find(surface) != std::string::npos) {
                    purge.push_back(fp);
                  }
                  return true;
                });
  for (const uint64_t fp : purge) dic_->Erase(fp);
  const bool unstaged = staging_->Erase(Fingerprint(reading, surface));
  if (!purge.empty() || unstaged) needs_sync_ = true;
}

bool UserHistoryStorage::IsPredictionOnlyEntry(uint64_t fp) const {
  auto lock = AcquireUniqueLock();
  return dic_->KindOf(fp) == storage::EntryKind::kPredictionOnly;
}

UserHistoryStorage::ConstEntrySnapshot UserHistoryStorage::LookupInternal(
    uint64_t fp, bool normal_only) const {
  auto lock = AcquireUniqueLock();
  const Entry* entry = dic_->Find(fp);
  if (entry != nullptr && normal_only &&
      dic_->KindOf(fp) != storage::EntryKind::kNormal) {
    entry = nullptr;
  }
  return ConstEntrySnapshot(entry, std::move(lock));
}

void UserHistoryStorage::ForEachInternal(
    bool normal_only,
    absl::FunctionRef<bool(uint64_t, const Entry&)> func) const {
  auto lock = AcquireUniqueLock();

  bool go_on = true;
  dic_->ForEach(storage::EntryKind::kNormal,
                [&](const uint64_t fp, const Entry& entry) {
                  go_on = func(fp, entry);
                  return go_on;
                });
  if (!go_on || normal_only) return;
  dic_->ForEach(storage::EntryKind::kPredictionOnly, func);
}

UserHistoryStorage::ConstEntrySnapshot UserHistoryStorage::NormalAt(
    size_t index) const {
  auto lock = AcquireUniqueLock();
  const Entry* found = nullptr;
  dic_->ForEach(storage::EntryKind::kNormal,
                [&](const uint64_t, const Entry& entry) {
                  if (index-- > 0) return true;
                  found = &entry;
                  return false;
                });
  return ConstEntrySnapshot(found, std::move(lock));
}

UserHistoryStorage::ConstEntrySnapshot UserHistoryStorage::FindIfNormal(
    absl::FunctionRef<bool(uint64_t, const Entry&)> func, int size) const {
  auto lock = AcquireUniqueLock();

  if (size < 0) size = dic_->size(storage::EntryKind::kNormal);

  const Entry* found = nullptr;
  dic_->ForEach(storage::EntryKind::kNormal,
                [&](const uint64_t fp, const Entry& entry) {
                  if (size-- <= 0) return false;
                  if (func(fp, entry)) {
                    found = &entry;
                    return false;
                  }
                  return true;
                });
  return ConstEntrySnapshot(found, std::move(lock));
}

UserHistoryStorage::ConstEntrySnapshot
UserHistoryStorage::ConversionView::Lookup(uint64_t fp) const {
  return storage_->LookupInternal(fp, /*normal_only=*/true);
}

UserHistoryStorage::ConstEntrySnapshot
UserHistoryStorage::ConversionView::FindIf(
    absl::FunctionRef<bool(uint64_t, const Entry&)> func, int size) const {
  return storage_->FindIfNormal(func, size);
}

void UserHistoryStorage::ConversionView::ForEach(
    absl::FunctionRef<bool(uint64_t, const Entry&)> func) const {
  storage_->ForEachInternal(/*normal_only=*/true, func);
}

UserHistoryStorage::ConstEntrySnapshot UserHistoryStorage::ConversionView::Head()
    const {
  return storage_->NormalAt(0);
}

UserHistoryStorage::ConstEntrySnapshot
UserHistoryStorage::ConversionView::HeadNext() const {
  return storage_->NormalAt(1);
}

UserHistoryStorage::ConstEntrySnapshot
UserHistoryStorage::ConversionView::NullEntry() const {
  auto lock = storage_->AcquireUniqueLock();
  return ConstEntrySnapshot(nullptr, std::move(lock));
}

bool UserHistoryStorage::ConversionView::IsEmpty() const {
  auto lock = storage_->AcquireUniqueLock();
  return storage_->dic_->size(storage::EntryKind::kNormal) == 0;
}

void UserHistoryStorage::PredictionView::ForEach(
    absl::FunctionRef<bool(uint64_t, const Entry&)> func) const {
  storage_->ForEachInternal(/*normal_only=*/false, func);
}

void UserHistoryStorage::PredictionView::ForEachPredictionOnly(
    absl::FunctionRef<bool(uint64_t, const Entry&)> func) const {
  auto lock = storage_->AcquireUniqueLock();
  storage_->dic_->ForEach(storage::EntryKind::kPredictionOnly, func);
}

UserHistoryStorage::ConstEntrySnapshot UserHistoryStorage::PredictionView::Lookup(
    uint64_t fp) const {
  return storage_->LookupInternal(fp, /*normal_only=*/false);
}

void UserHistoryStorage::Erase(absl::Span<const uint64_t> fps) const {
  if (fps.empty()) {
    return;
  }

  auto lock = AcquireUniqueLock();
  needs_sync_ = true;

  for (const uint64_t fp : fps) {
    dic_->Erase(fp);
  }
}

bool UserHistoryStorage::IsEmpty() const {
  auto lock = AcquireUniqueLock();
  return dic_->size() == 0;
}

// static
uint64_t UserHistoryStorage::Fingerprint(const absl::string_view key,
                                         const absl::string_view value) {
  return CityFingerprint(absl::StrCat(key, kDelimiter, value));
}

// static
uint32_t UserHistoryStorage::FingerprintDepereated(
    const absl::string_view key, const absl::string_view value) {
  return LegacyFingerprint32(absl::StrCat(key, kDelimiter, value));
}

// static
uint64_t UserHistoryStorage::Fingerprint(const Entry& entry) {
  return Fingerprint(entry.key(), entry.value());
}

// static
void UserHistoryStorage::MigrateNextEntries(
    mozc::user_history_predictor::UserHistory* absl_nonnull proto) {
  DCHECK(proto);

  bool migrated = true;
  for (const auto& entry : proto->entries()) {
    if (entry.next_entries_deprecated_size() > 0) {
      migrated = false;
      break;
    }
  }

  if (migrated) {
    return;
  }

  absl::flat_hash_map<uint32_t, uint64_t> old2new_fp;
  for (const auto& entry : proto->entries()) {
    const uint32_t old_fp = FingerprintDepereated(entry.key(), entry.value());
    const uint64_t new_fp = Fingerprint(entry.key(), entry.value());
    old2new_fp[old_fp] = new_fp;
  }

  for (auto& entry : *proto->mutable_entries()) {
    for (const auto& next_entry : entry.next_entries_deprecated()) {
      if (const auto it = old2new_fp.find(next_entry.entry_fp());
          it != old2new_fp.end()) {
        entry.add_next_entry_fps(it->second);
      }
    }
    entry.clear_next_entries_deprecated();
  }
}

}  // namespace mozc::prediction
