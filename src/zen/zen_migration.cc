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


#include "zen/zen_migration.h"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "base/file_util.h"
#include "protocol/config.pb.h"
#include "zen/zen_history.h"

#ifdef _WIN32
#include "base/win32/wide_char.h"
#include "base/win32/win_sandbox.h"
#endif  // _WIN32

namespace mozc {
namespace zen {
namespace {

namespace sfs = std::filesystem;

constexpr char kLastVersionFile[] = "last_version";

// Profile paths are UTF-8 (not the ANSI code page, on Windows).
sfs::path Utf8Path(const std::string& path) {
  return sfs::path(std::u8string(path.begin(), path.end()));
}

std::string Utf8String(const sfs::path& path) {
  const std::u8string u8 = path.u8string();
  return std::string(u8.begin(), u8.end());
}

// Writes `contents` to `path` atomically: beside it, then renamed over it
// (as ConfigFileStream does; on Windows, MoveFileEx is retried while another
// process has the file open).
bool WriteAtomically(const sfs::path& path, const std::string& contents) {
  const sfs::path tmp = sfs::path(path).concat(".tmp");
  bool written = false;
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    written = out && out.write(contents.data(), contents.size()) && out.flush();
  }
  if (!written) {
    LOG(ERROR) << "cannot write " << Utf8String(tmp);
  } else if (absl::Status s =
                 FileUtil::AtomicRename(Utf8String(tmp), Utf8String(path));
             !s.ok()) {
    LOG(ERROR) << "cannot rename " << Utf8String(tmp) << " to "
               << Utf8String(path) << ": " << s;
    written = false;
  }
  if (!written) {
    std::error_code ec;
    sfs::remove(tmp, ec);
  }
  return written;
}

// The next dot-separated part of `version` as a number (up to its first
// non-digit), removed from it; 0 once none is left.
unsigned long long NextPart(std::string_view& version) {
  const size_t dot = version.find('.');
  const std::string_view part = version.substr(0, dot);
  version = dot == std::string_view::npos ? std::string_view()
                                          : version.substr(dot + 1);
  unsigned long long number = 0;
  for (const char c : part) {
    if (c < '0' || c > '9') break;
    number = number * 10 + (c - '0');
  }
  return number;
}

// Steps.

// 1.0.0 linked the profile's user_dictionary.db to Mozc's on every start:
// that link becomes a copy of the file it points to. Any other link is the
// user's (e.g. to share Mozc's) and is kept.
bool CopyLinkOf100(const MigrationContext& context) {
  if (context.mozc_dir.empty()) {
    return true;  // no Mozc profile beside it
  }
  const sfs::path mozc = Utf8Path(context.mozc_dir) / "user_dictionary.db";
  const sfs::path own = Utf8Path(context.zen_dir) / "user_dictionary.db";
  std::error_code ec;
  if (!sfs::is_symlink(own, ec) || sfs::read_symlink(own, ec) != mozc) {
    return true;  // not that link
  }
  if (!sfs::exists(mozc, ec)) {  // pointing nowhere: Mozc has none
    sfs::remove(own, ec);
    return !ec;
  }
  // Copied beside it, then renamed over the link (not over the target).
  const sfs::path copy = sfs::path(own).concat(".copy");
  sfs::copy_file(mozc, copy, sfs::copy_options::overwrite_existing, ec);
  if (!ec) sfs::rename(copy, own, ec);
  if (ec) {
    LOG(ERROR) << "cannot copy " << mozc << " to " << own << ": "
               << ec.message();
    sfs::remove(copy, ec);
    return false;
  }
  return true;
}

// 1.0.0 and 1.1.0 auto-committed past 80 characters by default, and their
// settings dialog saved that value explicitly: the profile's config with
// exactly 80 gets the current default (the field is cleared); any other
// value was the user's choice. Unparsable files are left to ConfigHandler.
bool ResetOldAutoCommitChars(const MigrationContext& context) {
  const sfs::path path = Utf8Path(context.zen_dir) / "config1.db";
  std::error_code ec;
  if (!sfs::exists(path, ec)) {
    return true;  // nothing saved yet
  }
  config::Config config;
  {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      LOG(ERROR) << "cannot read " << Utf8String(path);
      return false;
    }
    if (!config.ParseFromIstream(&in)) {
      LOG(WARNING) << Utf8String(path) << " is broken; not migrated";
      return true;
    }
  }
  if (!config.has_zen_config() ||
      !config.zen_config().has_auto_commit_chars() ||
      config.zen_config().auto_commit_chars() != 80) {
    return true;
  }
  config.mutable_zen_config()->clear_auto_commit_chars();
  if (!WriteAtomically(path, config.SerializeAsString())) {
    return false;
  }
#ifdef _WIN32
  // As ConfigHandler does after writing it: the TIP reads it, in app
  // containers too.
  WinSandbox::EnsureAllApplicationPackagesPermisssion(
      win32::Utf8ToWide(Utf8String(path)),
      WinSandbox::AppContainerVisibilityType::kConfigFile);
#endif  // _WIN32
  LOG(INFO) << "auto_commit_chars: the old default 80 is now the default "
            << config::Config::ZenConfig().auto_commit_chars();
  return true;
}

// Before 1.4.0, Mozc's user history learned the content word of every
// committed segment, also of what zenz showed and the user did not change
// (今 of 今から), which put back what a correction took away (いま;
// zenz_learning.md §0), and its file has no prediction-only entries
// (prediction_history.md). Mozc's history (the user history, segment
// history and boundary history) is cleared once, and nothing else: zenz's
// own learning (zen_learning.db, the corrections of the user), the user
// dictionary and the settings are kept.
//
// On Linux the engine runs inside the input method, which keeps the history
// in memory and alone writes its files (also in another session of the
// user): the request is left for it (zen_history.h), applied when an input
// field next gets the focus.
bool ClearMozcHistoryRequestBefore140(const MigrationContext& context) {
  return RequestClearMozcHistory(context.zen_dir);
}

// The same on Windows: the server, which holds the process mutex, has not
// loaded the history yet, so its files can go.
bool ClearMozcHistoryFilesBefore140(const MigrationContext& context) {
  bool ok = true;
  for (const char* name : {"history.db", "segment.db", "boundary.db"}) {
    std::error_code ec;
    sfs::remove(Utf8Path(context.zen_dir) / name, ec);  // not there: fine
    if (ec) {
      LOG(ERROR) << "cannot remove " << name << ": " << ec.message();
      ok = false;
    }
  }
  return ok;
}

// The learning of zenz (zen_learning.db) of 1.3.x and older is of the format
// before the evidence of corrections (version 1, learned_store.h), which is
// not converted: it is kept beside as zen_learning.db.pre-1.4.0 and the
// learning starts again, once. The user dictionary and the settings are
// kept. (The store would not read it anyway: another version.)
bool ResetZenzLearningBefore140(const MigrationContext& context) {
  const sfs::path path = Utf8Path(context.zen_dir) / "zen_learning.db";
  std::error_code ec;
  if (!sfs::exists(path, ec)) return true;
  sfs::rename(path, sfs::path(path).concat(".pre-1.4.0"), ec);
  if (ec) {
    LOG(ERROR) << "cannot move zen_learning.db: " << ec.message();
    return false;
  }
  return true;
}
}  // namespace

int CompareVersions(std::string_view a, std::string_view b) {
  while (!a.empty() || !b.empty()) {
    const unsigned long long x = NextPart(a), y = NextPart(b);
    if (x != y) {
      return x < y ? -1 : 1;
    }
  }
  return 0;
}

std::span<const MigrationStep> MigrationSteps() {
  static const std::vector<MigrationStep>* const kSteps =
      new std::vector<MigrationStep>{
          {"user_dictionary.db link of 1.0.0", "1.1.0", kLinux,
           CopyLinkOf100},
          {"auto_commit_chars 80 of 1.1.0 and older", "1.2.0", kAllPlatforms,
           ResetOldAutoCommitChars},
          {"Mozc history before 1.4.0: request to clear it", "1.4.0",
           kLinux, ClearMozcHistoryRequestBefore140},
          {"Mozc history before 1.4.0: files cleared", "1.4.0",
           kWindows, ClearMozcHistoryFilesBefore140},
          {"zenz learning before 1.4.0: moved aside, started again", "1.4.0",
           kAllPlatforms, ResetZenzLearningBefore140},
      };
  return *kSteps;
}

bool Applies(const MigrationStep& step, Platforms platform,
             std::string_view last, std::string_view version) {
  return (step.platforms & platform) != 0 &&
         CompareVersions(last, step.before) < 0 &&
         CompareVersions(last, version) < 0;
}

bool RunMigrations(const MigrationContext& context, const std::string& version,
                   std::span<const MigrationStep> steps, Platforms platform) {
  const std::string last = LastVersion(context.zen_dir);
  for (const MigrationStep& step : steps) {
    if (!Applies(step, platform, last, version)) {
      continue;
    }
    LOG(INFO) << "migration from " << (last.empty() ? "none" : last)
              << " to " << version << ": " << step.name;
    if (!step.run(context)) {
      LOG(ERROR) << "migration failed: " << step.name
                 << " (tried again next start)";
      return false;
    }
  }
  return WriteAtomically(Utf8Path(context.zen_dir) / kLastVersionFile,
                         version + "\n");
}

std::string LastVersion(const std::string& zen_dir) {
  std::ifstream in(Utf8Path(zen_dir) / kLastVersionFile);
  std::string version;
  std::getline(in, version);
  return version;
}

}  // namespace zen
}  // namespace mozc
