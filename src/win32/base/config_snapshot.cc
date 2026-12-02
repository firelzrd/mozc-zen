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

#include "win32/base/config_snapshot.h"

#include <windows.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "absl/base/no_destructor.h"
#include "absl/base/thread_annotations.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/synchronization/mutex.h"
#include "base/config_file_stream.h"
#include "base/file_util.h"
#include "base/win32/wide_char.h"
#include "config/config_handler.h"
#include "protocol/config.pb.h"
#include "session/key_info_util.h"
#include "zen/file_change_check.h"

namespace mozc {
namespace win32 {
namespace {

using ::mozc::config::Config;
using Stamp = ::mozc::zen::FileChangeCheck::Stamp;

// The file's last write time, without opening it.
Stamp StampOf(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA data = {};
  if (path.empty() ||
      !::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
    return std::nullopt;
  }
  return (uint64_t{data.ftLastWriteTime.dwHighDateTime} << 32) |
         data.ftLastWriteTime.dwLowDateTime;
}

ConfigSnapshot::Info InfoOf(const Config& config) {
  ConfigSnapshot::Info info;
  info.use_kana_input = (config.preedit_method() == Config::KANA);
  info.use_keyboard_to_change_preedit_method =
      config.use_keyboard_to_change_preedit_method();
  info.use_mode_indicator = config.use_mode_indicator();
  info.direct_mode_keys = KeyInfoUtil::ExtractSortedDirectModeKeys(config);
  return info;
}

// The snapshot of the process and what decides when it is read again.
class Snapshots {
 public:
  static Snapshots& Instance() {
    static absl::NoDestructor<Snapshots> snapshots;
    return *snapshots;
  }

  Snapshots()
      // The file ConfigHandler reads and the server replaces:
      // <user_profile>/config1.db.
      : path_(ConfigFileStream::GetFileName(
            absl::StrFormat("user://config%d.db", config::kConfigVersion))),
        wide_path_(Utf8ToWide(path_)) {}

  ConfigSnapshot::Info Current() {
    absl::MutexLock lock(mutex_);
    if (info_.generation == 0) {
      RefreshLocked();
    }
    return info_;
  }

  uint64_t Refresh() {
    absl::MutexLock lock(mutex_);
    RefreshLocked();
    return info_.generation;
  }

 private:
  void RefreshLocked() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    // The time is taken before the read: a replacement after it shows as a
    // new time at the next check.
    const Stamp stamp = StampOf(wide_path_);
    if (!check_.ShouldRead(stamp)) {
      return;
    }
    std::optional<std::string> contents;
    if (absl::StatusOr<std::string> read = FileUtil::GetContents(path_);
        read.ok()) {
      contents = *std::move(read);
    } else if (stamp.has_value()) {
      // The file is there but could not be read now (e.g. a virus scanner
      // holds it): the snapshot stays (the defaults at first, as
      // ConfigHandler gives when it cannot read the file) and the file is
      // read again at the next check.
      check_.Retry();
      if (info_.generation == 0) {
        Use(Config());
      }
      return;
    }
    if (!check_.Accept(stamp, contents) && info_.generation != 0) {
      return;
    }
    // No file or a broken one gives the defaults, as in ConfigHandler.
    Config config;
    if (contents.has_value() && !config.ParseFromString(*contents)) {
      config.Clear();
    }
    Use(std::move(config));
  }

  void Use(Config config) ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    // As ConfigHandler normalizes a config it reads (the rest of its
    // normalization does not touch what the snapshot takes).
    if (config.session_keymap() == Config::NONE) {
      config.set_session_keymap(config::ConfigHandler::GetDefaultKeyMap());
    }
    info_ = InfoOf(config);
    info_.generation = ++last_generation_;
  }

  const std::string path_;
  const std::wstring wide_path_;
  absl::Mutex mutex_;
  zen::FileChangeCheck check_ ABSL_GUARDED_BY(mutex_);
  ConfigSnapshot::Info info_ ABSL_GUARDED_BY(mutex_);
  uint64_t last_generation_ ABSL_GUARDED_BY(mutex_) = 0;
};

}  // namespace

ConfigSnapshot::Info::Info()
    : use_kana_input(false),
      use_keyboard_to_change_preedit_method(false),
      use_mode_indicator(false),
      generation(0) {}

// static
bool ConfigSnapshot::Get(Info* info) {
  *info = Snapshots::Instance().Current();
  return true;
}

// static
uint64_t ConfigSnapshot::Refresh() { return Snapshots::Instance().Refresh(); }

}  // namespace win32
}  // namespace mozc
