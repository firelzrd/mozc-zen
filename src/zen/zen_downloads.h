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


// Where Mozc Zen keeps the models downloaded by the settings tool.

#ifndef MOZC_ZEN_ZEN_DOWNLOADS_H_
#define MOZC_ZEN_ZEN_DOWNLOADS_H_

#include <string>

namespace mozc {
namespace zen {

// The machine-wide directory of downloaded models, writable only by the
// administrators: on Linux /var/lib/mozc-zen, on Windows
// <ProgramData>\Mozc Zen (FOLDERID_ProgramData, usually C:\ProgramData).
// Only downloaded files are kept there; the packages install theirs
// elsewhere.
std::string ZenSystemDownloadDir();

// ZenSystemDownloadDir(), or $MOZC_ZEN_DOWNLOAD_DIR when that is set (for
// tests).
std::string ZenDownloadDir();

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ZEN_DOWNLOADS_H_
