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


#include "zen/zen_profile.h"

#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <system_error>

#include "absl/log/log.h"
#include "protocol/config.pb.h"

namespace mozc {
namespace zen {
namespace {

namespace sfs = std::filesystem;

constexpr char kLastVersionFile[] = "last_version";

// Copies `from` to `to` if `to` is not there (nor a link) and `from` is.
bool CopyIfMissing(const sfs::path& from, const sfs::path& to) {
  std::error_code ec;
  if (sfs::is_symlink(to, ec) || sfs::exists(to, ec) ||
      !sfs::exists(from, ec)) {
    return true;
  }
  sfs::copy_file(from, to, ec);
  if (ec) {
    LOG(ERROR) << "cannot copy " << from << " to " << to << ": "
               << ec.message();
    return false;
  }
  return true;
}

// The link 1.0.0 made (`own` to `mozc`) becomes a copy of `mozc`.
bool CopyLinkOf100(const sfs::path& mozc, const sfs::path& own) {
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
// settings dialog saved that value explicitly: the profile's config `path`
// with exactly 80 gets the current default (the field is cleared); any other
// value was the user's choice. Unparsable files are left to ConfigHandler.
bool ResetOldAutoCommitChars(const sfs::path& path) {
  std::error_code ec;
  if (!sfs::exists(path, ec)) {
    return true;  // nothing saved yet
  }
  config::Config config;
  {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      LOG(ERROR) << "cannot read " << path;
      return false;
    }
    if (!config.ParseFromIstream(&in)) {
      LOG(WARNING) << path << " is broken; not migrated";
      return true;
    }
  }
  if (!config.has_zen_config() ||
      !config.zen_config().has_auto_commit_chars() ||
      config.zen_config().auto_commit_chars() != 80) {
    return true;
  }
  config.mutable_zen_config()->clear_auto_commit_chars();
  // Written beside it, then renamed over it (as ConfigFileStream does).
  const sfs::path tmp = sfs::path(path).concat(".tmp");
  bool written = false;
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    written = out && config.SerializeToOstream(&out) && out.flush();
  }
  if (written) sfs::rename(tmp, path, ec);
  if (!written || ec) {
    LOG(ERROR) << "cannot write " << path << ": " << ec.message();
    sfs::remove(tmp, ec);
    return false;
  }
  LOG(INFO) << "auto_commit_chars: the old default 80 is now the default "
            << config::Config::ZenConfig().auto_commit_chars();
  return true;
}

}  // namespace

std::string LastVersion(const std::string& zen_dir) {
  std::ifstream in(sfs::path(zen_dir) / kLastVersionFile);
  std::string version;
  std::getline(in, version);
  return version;
}

bool PrepareProfile(const std::string& mozc_dir, const std::string& zen_dir,
                    const std::string& version) {
  const sfs::path mozc(mozc_dir), zen(zen_dir);
  const std::string last = LastVersion(zen_dir);
  bool ok = true;
  if (last.empty()) {
    ok &= CopyLinkOf100(mozc / "user_dictionary.db",
                        zen / "user_dictionary.db");
  }
  // Before the first-run copy: Mozc's own config is not migrated.
  if (last != version && (last.empty() || last == "1.1.0")) {
    ok &= ResetOldAutoCommitChars(zen / "config1.db");
  }
  ok &= CopyIfMissing(mozc / "config1.db", zen / "config1.db");
  ok &= CopyIfMissing(mozc / "user_dictionary.db", zen / "user_dictionary.db");
  if (!ok) {
    return false;  // tried again next time
  }
  std::ofstream out(zen / kLastVersionFile, std::ios::trunc);
  out << version << "\n";
  return static_cast<bool>(out);
}

}  // namespace zen
}  // namespace mozc
