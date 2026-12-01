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


// Installing and removing the downloaded models in the download directory
// (ZenDownloadDir), for the model helper (zen_model_helper_main.cc), which
// the settings tool runs with administrator rights.

#ifndef MOZC_ZEN_ZEN_MODEL_INSTALL_H_
#define MOZC_ZEN_ZEN_MODEL_INSTALL_H_

#include <cstddef>
#include <cstdint>
#include <string>

namespace mozc {
namespace zen {

// A model file that can be downloaded: its name in the download directory,
// where it comes from, and its size and SHA-256 (lowercase hex).
struct ZenModelFile {
  const char* name;
  const char* url;
  uint64_t size;
  const char* sha256;
};

// zenz-v2.5-medium by Keita Miwa (CC BY-SA 4.0), as q8_0 GGUF; the URL is
// pinned to the commit that added the file.
inline constexpr ZenModelFile kZenzMediumModel = {
    "zenz-medium.gguf",
    "https://huggingface.co/firelzrd/zenz-v2.5-medium-GGUF/resolve/"
    "3365899307e30beeee5bdead62cddc3320ce54bb/zenz-v2.5-medium-q8_0.gguf",
    333081408,
    "8e3a8a288c070d699bd7fcbf59c584c5108d2f849467db6e910245ecc8bc2995",
};

// SHA-256 (FIPS 180-4).
class Sha256 {
 public:
  Sha256();
  void Update(const void* data, size_t size);
  // The digest as lowercase hex; the object is spent afterwards.
  std::string HexDigest();

 private:
  void Block(const uint8_t* block);
  uint32_t state_[8];
  uint8_t buffer_[64];
  size_t buffered_ = 0;
  uint64_t length_ = 0;
};

// The model helper's exit codes.
enum ModelHelperResult : int {
  kModelHelperOk = 0,
  kModelHelperUsage = 2,
  // The file is not the expected one (size or SHA-256): nothing installed.
  kModelHelperVerificationFailed = 3,
  kModelHelperIoError = 4,
  // Windows: the file is in use (the input method has it open); it is
  // deleted when Windows restarts.
  kModelHelperRemovedAtRestart = 5,
  // The download directory is not a directory owned by the administrators
  // (or, unprivileged, by the user), or is a link.
  kModelHelperUnsafeDirectory = 6,
};

// Whether this process has administrator rights (root; on Windows, an
// elevated administrator or SYSTEM).
bool ModelHelperIsPrivileged();

// The directory the helper works on: ZenSystemDownloadDir() with
// administrator rights, otherwise ZenDownloadDir() (tests).
std::string ModelHelperDir();

// Copies `source` into `dir` (created when missing; on Windows readable by
// the users, writable only by the administrators), checks the copy's size
// and SHA-256 against `model`, and only then puts it in place as
// dir/model.name (mode 0644), atomically. On any failure nothing changes
// and no partial file remains. `error` gets a message for the log.
ModelHelperResult InstallModel(const std::string& dir,
                               const ZenModelFile& model,
                               const std::string& source, std::string* error);

// Removes dir/model.name and leftovers of interrupted installs, then the
// directory when it is empty. Nothing to remove is not an error.
ModelHelperResult RemoveModel(const std::string& dir,
                              const ZenModelFile& model, std::string* error);

// Removes the directory with everything in it (uninstall). A link is
// removed, not followed.
ModelHelperResult PurgeDownloads(const std::string& dir, std::string* error);

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ZEN_MODEL_INSTALL_H_
