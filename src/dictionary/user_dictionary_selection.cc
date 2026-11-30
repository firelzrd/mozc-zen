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

#include "dictionary/user_dictionary_selection.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "base/file_util.h"
#include "base/system_util.h"

namespace mozc {
namespace dictionary {
namespace {

constexpr absl::string_view kFileName = "disabled_user_dictionaries";

}  // namespace

std::string GetDisabledUserDictionariesFileName() {
  return FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(), kFileName);
}

absl::flat_hash_set<uint64_t> ParseDisabledUserDictionaryIds(
    const absl::string_view content) {
  absl::flat_hash_set<uint64_t> ids;
  for (absl::string_view line : absl::StrSplit(content, '\n')) {
    if (const size_t pos = line.find('#'); pos != absl::string_view::npos) {
      line = line.substr(0, pos);
    }
    line = absl::StripAsciiWhitespace(line);
    // Digits only (SimpleAtoi alone would accept a sign).
    const auto is_digit = [](char c) { return absl::ascii_isdigit(c); };
    if (line.empty() || !std::all_of(line.begin(), line.end(), is_digit)) {
      continue;
    }
    uint64_t id = 0;
    if (absl::SimpleAtoi(line, &id)) {  // fails on overflow
      ids.insert(id);
    }
  }
  return ids;
}

std::string SerializeDisabledUserDictionaryIds(
    const absl::flat_hash_set<uint64_t>& ids) {
  std::vector<uint64_t> sorted(ids.begin(), ids.end());
  std::sort(sorted.begin(), sorted.end());
  std::string content =
      "# User dictionaries unchecked in the Mozc Zen dictionary tool.\n"
      "# One dictionary id per line.\n";
  for (const uint64_t id : sorted) {
    absl::StrAppend(&content, id, "\n");
  }
  return content;
}

absl::flat_hash_set<uint64_t> ReadDisabledUserDictionaryIds(
    const absl::string_view filename) {
  if (absl::Status s = FileUtil::FileExists(filename); !s.ok()) {
    if (!absl::IsNotFound(s)) {
      LOG(WARNING) << "Cannot access " << filename << ": " << s;
    }
    return {};  // nothing disabled
  }
  absl::StatusOr<std::string> content = FileUtil::GetContents(filename);
  if (!content.ok()) {
    LOG(WARNING) << "Cannot read " << filename << ": " << content.status();
    return {};
  }
  return ParseDisabledUserDictionaryIds(*content);
}

absl::Status WriteDisabledUserDictionaryIds(
    const absl::string_view filename,
    const absl::flat_hash_set<uint64_t>& ids) {
  const std::string tmp_filename = absl::StrCat(filename, ".tmp");
  absl::Status s = FileUtil::SetContents(
      tmp_filename, SerializeDisabledUserDictionaryIds(ids));
  if (s.ok()) {
    s = FileUtil::AtomicRename(tmp_filename, filename);
  }
  if (!s.ok()) {
    FileUtil::UnlinkIfExists(tmp_filename).IgnoreError();
  }
  return s;
}

}  // namespace dictionary
}  // namespace mozc
