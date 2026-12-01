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



#include <cstdlib>
#include <fstream>
#include <string>

#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "zen/zen_downloads.h"
#include "zen/zen_settings.h"

namespace mozc {
namespace zen {
namespace {

void SetEnv(const char* name, const std::string& value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else   // _WIN32
  if (value.empty()) {
    unsetenv(name);
  } else {
    setenv(name, value.c_str(), 1);
  }
#endif  // _WIN32
}

void Touch(const std::string& path) { std::ofstream(path) << "model"; }

// The test's own data directories: the user's and the download directory.
class FindZenDataFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    SetEnv("MOZC_ZEN_DATA_DIR", "");
    SetEnv("XDG_DATA_HOME", user_.path());
    SetEnv("MOZC_ZEN_DOWNLOAD_DIR", downloads_.path());
    ASSERT_TRUE(
        FileUtil::CreateDirectory(FileUtil::JoinPath(user_.path(), "mozc-zen"))
            .ok());
  }
  void TearDown() override {
    SetEnv("XDG_DATA_HOME", "");
    SetEnv("MOZC_ZEN_DOWNLOAD_DIR", "");
  }

  TempDirectory user_ = testing::MakeTempDirectoryOrDie();
  TempDirectory downloads_ = testing::MakeTempDirectoryOrDie();
  // Not a name any package installs.
  const std::string name_ = "zen-settings-test.gguf";
};

TEST_F(FindZenDataFileTest, FindsADownloadedFile) {
  EXPECT_EQ(FindZenDataFile(name_), "");
  const std::string downloaded = FileUtil::JoinPath(downloads_.path(), name_);
  Touch(downloaded);
  EXPECT_EQ(FindZenDataFile(name_), downloaded);
  ASSERT_TRUE(FileUtil::Unlink(downloaded).ok());
  EXPECT_EQ(FindZenDataFile(name_), "");
}

#ifndef _WIN32
TEST_F(FindZenDataFileTest, TheUsersOwnFileComesFirst) {
  const std::string own =
      FileUtil::JoinPath({user_.path(), "mozc-zen", name_});
  Touch(FileUtil::JoinPath(downloads_.path(), name_));
  Touch(own);
  EXPECT_EQ(FindZenDataFile(name_), own);
}
#endif  // _WIN32

TEST(ZenDownloadDirTest, TheSystemDirectoryUnlessOverridden) {
  SetEnv("MOZC_ZEN_DOWNLOAD_DIR", "");
#ifdef _WIN32
  EXPECT_TRUE(ZenSystemDownloadDir().ends_with("\\Mozc Zen"));
#else   // _WIN32
  EXPECT_EQ(ZenSystemDownloadDir(), "/var/lib/mozc-zen");
#endif  // _WIN32
  EXPECT_EQ(ZenDownloadDir(), ZenSystemDownloadDir());
  SetEnv("MOZC_ZEN_DOWNLOAD_DIR", "/tmp/elsewhere");
  EXPECT_EQ(ZenDownloadDir(), "/tmp/elsewhere");
  SetEnv("MOZC_ZEN_DOWNLOAD_DIR", "");
}

}  // namespace
}  // namespace zen
}  // namespace mozc
