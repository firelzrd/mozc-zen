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
#include <string>
#include <system_error>

#include "absl/log/log.h"
#include "zen/zen_migration.h"

namespace mozc {
namespace zen {
namespace {

namespace sfs = std::filesystem;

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

}  // namespace

bool PrepareProfile(const std::string& mozc_dir, const std::string& zen_dir,
                    const std::string& version) {
  bool ok = RunMigrations({.zen_dir = zen_dir, .mozc_dir = mozc_dir}, version);
  const sfs::path mozc(mozc_dir), zen(zen_dir);
  ok &= CopyIfMissing(mozc / "config1.db", zen / "config1.db");
  ok &= CopyIfMissing(mozc / "user_dictionary.db", zen / "user_dictionary.db");
  return ok;
}

}  // namespace zen
}  // namespace mozc
