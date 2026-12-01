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



#include "zen/zen_model_install.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "base/file/temp_dir.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "zen/zen_downloads.h"

#ifndef _WIN32
#include <sys/stat.h>
#endif  // _WIN32

namespace mozc {
namespace zen {
namespace {

namespace fs = std::filesystem;

std::string Sha(const std::string& data) {
  Sha256 sha;
  sha.Update(data.data(), data.size());
  return sha.HexDigest();
}

TEST(Sha256Test, KnownDigests) {
  EXPECT_EQ(Sha(""),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  EXPECT_EQ(Sha("abc"),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  EXPECT_EQ(Sha("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  // A million 'a', in uneven pieces.
  Sha256 sha;
  const std::string a(7919, 'a');
  size_t left = 1000000;
  for (size_t n = 1; left > 0; n = n * 3 % 7919 + 1) {
    const size_t piece = std::min(n, left);
    sha.Update(a.data(), piece);
    left -= piece;
  }
  EXPECT_EQ(sha.HexDigest(),
            "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

class ModelInstallTest : public ::testing::Test {
 protected:
  // A small "model": its content, size and SHA-256.
  ModelInstallTest()
      : content_(5000, 'z'),
        sha_(Sha(content_)),
        model_{"zenz-test.gguf", "", content_.size(), sha_.c_str()},
        dir_((fs::path(temp_.path()) / "downloads").string()),
        target_((fs::path(dir_) / model_.name).string()) {}

  std::string Write(const std::string& name, const std::string& data) {
    const std::string path = (fs::path(temp_.path()) / name).string();
    std::ofstream(path, std::ios::binary) << data;
    return path;
  }
  static std::string Read(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
  }
  // The names in the download directory.
  std::vector<std::string> Files() const {
    std::vector<std::string> names;
    if (!fs::exists(dir_)) return names;
    for (const auto& e : fs::directory_iterator(dir_)) {
      names.push_back(e.path().filename().string());
    }
    return names;
  }

  TempDirectory temp_ = testing::MakeTempDirectoryOrDie();
  const std::string content_;
  const std::string sha_;
  const ZenModelFile model_;
  const std::string dir_;
  const std::string target_;
  std::string error_;
};

TEST_F(ModelInstallTest, InstallsTheVerifiedFile) {
  const std::string source = Write("download", content_);
  ASSERT_EQ(InstallModel(dir_, model_, source, &error_), kModelHelperOk)
      << error_;
  EXPECT_EQ(Read(target_), content_);
  EXPECT_EQ(Files(), std::vector<std::string>{model_.name});
#ifndef _WIN32
  struct stat st;
  ASSERT_EQ(stat(target_.c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 07777, 0644);
  ASSERT_EQ(stat(dir_.c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 07777, 0755);
#endif  // _WIN32
  // Again (replaces it).
  EXPECT_EQ(InstallModel(dir_, model_, source, &error_), kModelHelperOk);
  EXPECT_EQ(Files(), std::vector<std::string>{model_.name});
}

TEST_F(ModelInstallTest, RejectsAnotherFile) {
  std::string other = content_;
  other[1234] = 'y';
  EXPECT_EQ(InstallModel(dir_, model_, Write("other", other), &error_),
            kModelHelperVerificationFailed);
  EXPECT_TRUE(Files().empty());
  EXPECT_EQ(InstallModel(dir_, model_, Write("short", content_.substr(1)),
                         &error_),
            kModelHelperVerificationFailed);
  EXPECT_EQ(InstallModel(dir_, model_, Write("long", content_ + "z"), &error_),
            kModelHelperVerificationFailed);
  EXPECT_EQ(InstallModel(dir_, model_, Write("missing", "") + ".none",
                         &error_),
            kModelHelperIoError);
  EXPECT_TRUE(Files().empty());
}

TEST_F(ModelInstallTest, RemovesTheFileLeftoversAndTheDirectory) {
  // Nothing to remove.
  EXPECT_EQ(RemoveModel(dir_, model_, &error_), kModelHelperOk);
  ASSERT_EQ(InstallModel(dir_, model_, Write("download", content_), &error_),
            kModelHelperOk);
  Write("downloads/.zenz-test.gguf.123.tmp", "partial");
  EXPECT_EQ(RemoveModel(dir_, model_, &error_), kModelHelperOk) << error_;
  EXPECT_FALSE(fs::exists(dir_));
}

TEST_F(ModelInstallTest, KeepsTheDirectoryWithOtherFiles) {
  ASSERT_EQ(InstallModel(dir_, model_, Write("download", content_), &error_),
            kModelHelperOk);
  Write("downloads/other", "other");
  EXPECT_EQ(RemoveModel(dir_, model_, &error_), kModelHelperOk);
  EXPECT_EQ(Files(), std::vector<std::string>{"other"});
}

TEST_F(ModelInstallTest, PurgeRemovesEverything) {
  ASSERT_EQ(InstallModel(dir_, model_, Write("download", content_), &error_),
            kModelHelperOk);
  Write("downloads/other", "other");
  EXPECT_EQ(PurgeDownloads(dir_, &error_), kModelHelperOk);
  EXPECT_FALSE(fs::exists(dir_));
  EXPECT_EQ(PurgeDownloads(dir_, &error_), kModelHelperOk);
}

#ifndef _WIN32
TEST_F(ModelInstallTest, DoesNotFollowALink) {
  const std::string elsewhere = (fs::path(temp_.path()) / "elsewhere").string();
  fs::create_directory(elsewhere);
  fs::create_directory_symlink(elsewhere, dir_);
  EXPECT_EQ(InstallModel(dir_, model_, Write("download", content_), &error_),
            kModelHelperUnsafeDirectory);
  EXPECT_EQ(RemoveModel(dir_, model_, &error_), kModelHelperUnsafeDirectory);
  EXPECT_TRUE(fs::is_empty(elsewhere));
  Write("elsewhere/keep", "keep");
  EXPECT_EQ(PurgeDownloads(dir_, &error_), kModelHelperOk);
  EXPECT_FALSE(fs::exists(fs::symlink_status(dir_)));
  EXPECT_TRUE(fs::exists(fs::path(elsewhere) / "keep"));
}

TEST_F(ModelInstallTest, RefusesADirectoryWritableByOthers) {
  fs::create_directory(dir_);
  chmod(dir_.c_str(), 0777);
  EXPECT_EQ(InstallModel(dir_, model_, Write("download", content_), &error_),
            kModelHelperUnsafeDirectory);
}
#endif  // _WIN32

TEST(ModelHelperDirTest, TheSystemDirectoryWhenPrivileged) {
  if (ModelHelperIsPrivileged()) {
    EXPECT_EQ(ModelHelperDir(), ZenSystemDownloadDir());
  } else {
    EXPECT_EQ(ModelHelperDir(), ZenDownloadDir());
  }
}

TEST(ZenzMediumModelTest, IsPinned) {
  EXPECT_STREQ(kZenzMediumModel.name, "zenz-medium.gguf");
  EXPECT_EQ(kZenzMediumModel.size, 333081408u);
  EXPECT_EQ(std::string(kZenzMediumModel.sha256).size(), 64u);
}

}  // namespace
}  // namespace zen
}  // namespace mozc
