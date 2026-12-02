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

#ifndef MOZC_ZEN_FILE_CHANGE_CHECK_H_
#define MOZC_ZEN_FILE_CHANGE_CHECK_H_

// Whether a file that another process replaces (writes a temporary file and
// renames it over the old one) has new contents, for a reader that mostly
// looks only at the file's last write time: the Windows TIP and config1.db,
// which mozc_server writes. The caller gets the time (one cheap stat) and
// reads the file only when told to.
//
// A file replaced again within the same tick of the file system's clock
// keeps its time (NTFS takes the time from a clock that advances every few
// ms), so after a change of the time or of the contents the file is read
// once more at the next check; a reread with the same contents is no change.
//
// A state machine without file access (tested on the host); not
// thread-safe.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mozc {
namespace zen {

class FileChangeCheck {
 public:
  // The file's last write time; std::nullopt when there is no file (or it
  // cannot be looked at).
  using Stamp = std::optional<uint64_t>;

  FileChangeCheck() = default;
  FileChangeCheck(const FileChangeCheck&) = delete;
  FileChangeCheck& operator=(const FileChangeCheck&) = delete;

  // Whether the file is to be read now: nothing was read yet, its time
  // changed, or the last read is to be confirmed or retried.
  bool ShouldRead(Stamp stamp) const;

  // What a read gave (std::nullopt: no file), with the time looked at
  // before the read. Returns whether the contents differ from those last
  // accepted (true for the first ones), that is whether the caller has to
  // use them.
  bool Accept(Stamp stamp, std::optional<std::string_view> contents);

  // The read failed although the file is there (e.g. another process held
  // it for a moment): the file is read again at the next check.
  void Retry() { recheck_ = true; }

 private:
  bool read_ = false;  // Accept() was called
  bool recheck_ = false;
  Stamp stamp_;
  std::optional<std::string> contents_;
};

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_FILE_CHANGE_CHECK_H_
