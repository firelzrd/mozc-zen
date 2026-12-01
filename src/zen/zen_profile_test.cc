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
#include <string>

#include "protocol/config.pb.h"
#include "testing/gunit.h"
#include "zen/zen_migration.h"

namespace mozc {
namespace zen {
namespace {

namespace sfs = std::filesystem;

class ZenProfileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = sfs::path(::testing::TempDir()) /
            ::testing::UnitTest::GetInstance()->current_test_info()->name();
    sfs::remove_all(root_);
    sfs::create_directories(mozc_dir());
    sfs::create_directories(zen_dir());
  }
  void TearDown() override { sfs::remove_all(root_); }

  sfs::path mozc_dir() const { return root_ / "mozc"; }
  sfs::path zen_dir() const { return root_ / "mozc-zen"; }
  bool Prepare() {
    return PrepareProfile(mozc_dir().string(), zen_dir().string(), "1.0.1");
  }
  static void Write(const sfs::path& path, const std::string& text) {
    std::ofstream(path) << text;
  }
  static std::string Read(const sfs::path& path) {
    std::ifstream in(path);
    std::string text;
    std::getline(in, text);
    return text;
  }

  sfs::path root_;
};

TEST_F(ZenProfileTest, FirstRunCopiesMozcs) {
  Write(mozc_dir() / "config1.db", "config");
  Write(mozc_dir() / "user_dictionary.db", "dictionary");
  EXPECT_TRUE(Prepare());
  EXPECT_FALSE(sfs::is_symlink(zen_dir() / "user_dictionary.db"));
  EXPECT_EQ(Read(zen_dir() / "config1.db"), "config");
  EXPECT_EQ(Read(zen_dir() / "user_dictionary.db"), "dictionary");
  EXPECT_EQ(LastVersion(zen_dir().string()), "1.0.1");
}

TEST_F(ZenProfileTest, OwnFilesAreKept) {
  Write(mozc_dir() / "user_dictionary.db", "mozc");
  Write(zen_dir() / "user_dictionary.db", "zen");
  EXPECT_TRUE(Prepare());
  EXPECT_EQ(Read(zen_dir() / "user_dictionary.db"), "zen");
}

TEST_F(ZenProfileTest, TheLinkOf100BecomesACopy) {
  Write(mozc_dir() / "user_dictionary.db", "mozc");
  sfs::create_symlink(mozc_dir() / "user_dictionary.db",
                      zen_dir() / "user_dictionary.db");
  EXPECT_TRUE(Prepare());
  EXPECT_FALSE(sfs::is_symlink(zen_dir() / "user_dictionary.db"));
  EXPECT_EQ(Read(zen_dir() / "user_dictionary.db"), "mozc");
  EXPECT_EQ(Read(mozc_dir() / "user_dictionary.db"), "mozc");
}

TEST_F(ZenProfileTest, TheUsersLinksAreKept) {
  // A link once the version is recorded.
  Write(mozc_dir() / "user_dictionary.db", "mozc");
  EXPECT_TRUE(Prepare());
  sfs::remove(zen_dir() / "user_dictionary.db");
  sfs::create_symlink(mozc_dir() / "user_dictionary.db",
                      zen_dir() / "user_dictionary.db");
  EXPECT_TRUE(Prepare());
  EXPECT_TRUE(sfs::is_symlink(zen_dir() / "user_dictionary.db"));

  // A link elsewhere, after 1.0.0.
  sfs::remove(zen_dir() / "last_version");
  sfs::remove(zen_dir() / "user_dictionary.db");
  Write(root_ / "shared.db", "shared");
  sfs::create_symlink(root_ / "shared.db", zen_dir() / "user_dictionary.db");
  EXPECT_TRUE(Prepare());
  EXPECT_TRUE(sfs::is_symlink(zen_dir() / "user_dictionary.db"));
}

TEST_F(ZenProfileTest, ALinkOf100ToNothingIsRemoved) {
  sfs::create_symlink(mozc_dir() / "user_dictionary.db",
                      zen_dir() / "user_dictionary.db");
  EXPECT_TRUE(Prepare());
  EXPECT_FALSE(sfs::is_symlink(zen_dir() / "user_dictionary.db"));
  EXPECT_FALSE(sfs::exists(zen_dir() / "user_dictionary.db"));
}

TEST_F(ZenProfileTest, AFailedMigrationIsNotRecorded) {
  // Mozc's dictionary cannot be copied (a directory here).
  sfs::create_directory(mozc_dir() / "user_dictionary.db");
  sfs::create_symlink(mozc_dir() / "user_dictionary.db",
                      zen_dir() / "user_dictionary.db");
  EXPECT_FALSE(Prepare());
  EXPECT_TRUE(LastVersion(zen_dir().string()).empty());
  EXPECT_TRUE(sfs::is_symlink(zen_dir() / "user_dictionary.db"));
}

class AutoCommitCharsMigrationTest : public ZenProfileTest {
 protected:
  sfs::path config_path() const { return zen_dir() / "config1.db"; }
  void WriteConfig(int auto_commit_chars) {
    config::Config config;
    config.mutable_zen_config()->set_auto_commit_chars(auto_commit_chars);
    config.mutable_zen_config()->set_hold_ms(300);  // another setting
    std::ofstream out(config_path(), std::ios::binary);
    ASSERT_TRUE(config.SerializeToOstream(&out));
  }
  config::Config ReadConfig() const {
    config::Config config;
    std::ifstream in(config_path(), std::ios::binary);
    EXPECT_TRUE(config.ParseFromIstream(&in));
    return config;
  }
  void SetLastVersion(const std::string& version) {
    Write(zen_dir() / "last_version", version + "\n");
  }
  // The version that runs, after 1.1.0.
  bool Prepare() {
    return PrepareProfile(mozc_dir().string(), zen_dir().string(), "1.2.0");
  }
  // The other settings are kept.
  void ExpectRest() const {
    EXPECT_EQ(ReadConfig().zen_config().hold_ms(), 300);
  }
};

TEST_F(AutoCommitCharsMigrationTest, TheDefaultIs40) {
  EXPECT_EQ(config::Config::ZenConfig().auto_commit_chars(), 40);
}

TEST_F(AutoCommitCharsMigrationTest, The80Of100IsReset) {
  WriteConfig(80);  // no last_version: 1.0.0
  EXPECT_TRUE(Prepare());
  const config::Config config = ReadConfig();
  EXPECT_FALSE(config.zen_config().has_auto_commit_chars());
  EXPECT_EQ(config.zen_config().auto_commit_chars(), 40);
  ExpectRest();
  EXPECT_EQ(LastVersion(zen_dir().string()), "1.2.0");
}

TEST_F(AutoCommitCharsMigrationTest, The80Of110IsReset) {
  WriteConfig(80);
  SetLastVersion("1.1.0");
  EXPECT_TRUE(Prepare());
  EXPECT_FALSE(ReadConfig().zen_config().has_auto_commit_chars());
  ExpectRest();
  EXPECT_EQ(LastVersion(zen_dir().string()), "1.2.0");
}

TEST_F(AutoCommitCharsMigrationTest, OtherValuesAreKept) {
  WriteConfig(60);
  SetLastVersion("1.1.0");
  EXPECT_TRUE(Prepare());
  EXPECT_EQ(ReadConfig().zen_config().auto_commit_chars(), 60);
  ExpectRest();
}

TEST_F(AutoCommitCharsMigrationTest, OnlyOnce) {
  // The recorded version is the running one: 80 was chosen since.
  WriteConfig(80);
  SetLastVersion("1.1.0");
  EXPECT_TRUE(
      PrepareProfile(mozc_dir().string(), zen_dir().string(), "1.1.0"));
  EXPECT_EQ(ReadConfig().zen_config().auto_commit_chars(), 80);

  // After the migration, 80 chosen again is kept.
  EXPECT_TRUE(Prepare());
  WriteConfig(80);
  EXPECT_TRUE(Prepare());
  EXPECT_EQ(ReadConfig().zen_config().auto_commit_chars(), 80);

  // Later versions do not migrate.
  SetLastVersion("1.2.0");
  EXPECT_TRUE(
      PrepareProfile(mozc_dir().string(), zen_dir().string(), "1.3.0"));
  EXPECT_EQ(ReadConfig().zen_config().auto_commit_chars(), 80);
}

TEST_F(AutoCommitCharsMigrationTest, NoConfigNeedsNothing) {
  EXPECT_TRUE(Prepare());
  EXPECT_FALSE(sfs::exists(config_path()));
  EXPECT_EQ(LastVersion(zen_dir().string()), "1.2.0");
}

TEST_F(AutoCommitCharsMigrationTest, MozcsConfigIsNotMigrated) {
  // The first run copies Mozc's config as it is (and never changes Mozc's).
  config::Config config;
  config.mutable_zen_config()->set_auto_commit_chars(80);
  {
    std::ofstream out(mozc_dir() / "config1.db", std::ios::binary);
    ASSERT_TRUE(config.SerializeToOstream(&out));
  }
  EXPECT_TRUE(Prepare());
  EXPECT_EQ(ReadConfig().zen_config().auto_commit_chars(), 80);
}

TEST_F(AutoCommitCharsMigrationTest, AFailureIsTriedAgain) {
  // The new config cannot be written (a directory is in the way).
  WriteConfig(80);
  SetLastVersion("1.1.0");
  const sfs::path tmp = sfs::path(config_path()).concat(".tmp");
  sfs::create_directories(tmp / "x");
  EXPECT_FALSE(Prepare());
  EXPECT_EQ(LastVersion(zen_dir().string()), "1.1.0");
  EXPECT_EQ(ReadConfig().zen_config().auto_commit_chars(), 80);
  sfs::remove_all(tmp);
  EXPECT_TRUE(Prepare());
  EXPECT_FALSE(ReadConfig().zen_config().has_auto_commit_chars());
  EXPECT_EQ(LastVersion(zen_dir().string()), "1.2.0");
}

}  // namespace
}  // namespace zen
}  // namespace mozc
