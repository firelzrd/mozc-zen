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


#include "zen/zen_history.h"
#include "zen/zen_migration.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "protocol/config.pb.h"
#include "testing/gunit.h"

namespace mozc {
namespace zen {
namespace {

namespace sfs = std::filesystem;

TEST(CompareVersionsTest, Numeric) {
  EXPECT_EQ(CompareVersions("1.1.0", "1.1.0"), 0);
  EXPECT_LT(CompareVersions("1.1.0", "1.2.0"), 0);
  EXPECT_GT(CompareVersions("1.2.0", "1.1.9"), 0);
  EXPECT_LT(CompareVersions("1.9.0", "1.10.0"), 0);  // not as strings
  EXPECT_LT(CompareVersions("1.1.9", "2.0.0"), 0);
}

TEST(CompareVersionsTest, MissingPartsAreZero) {
  EXPECT_EQ(CompareVersions("1.2", "1.2.0"), 0);
  EXPECT_EQ(CompareVersions("", "0"), 0);
  EXPECT_EQ(CompareVersions("", "0.0.0"), 0);
  EXPECT_LT(CompareVersions("", "1.0.0"), 0);  // no last_version
  EXPECT_LT(CompareVersions("1.2", "1.2.1"), 0);
}

TEST(CompareVersionsTest, SuffixesAreIgnored) {
  EXPECT_EQ(CompareVersions("1.2.0-rc1", "1.2.0"), 0);
  EXPECT_EQ(CompareVersions("1.2.0\r", "1.2.0"), 0);
}

TEST(AppliesTest, ByRangeAndPlatform) {
  const MigrationStep step{"step", "1.2.0", kWindows, nullptr};
  EXPECT_TRUE(Applies(step, kWindows, "", "1.2.0"));
  EXPECT_TRUE(Applies(step, kWindows, "1.1.0", "1.2.0"));
  EXPECT_TRUE(Applies(step, kWindows, "1.1.9", "1.3.0"));
  EXPECT_FALSE(Applies(step, kWindows, "1.2.0", "1.3.0"));  // not before
  EXPECT_FALSE(Applies(step, kWindows, "1.3.0", "1.4.0"));
  EXPECT_FALSE(Applies(step, kLinux, "1.1.0", "1.2.0"));  // other platform
}

TEST(AppliesTest, NeverAtTheRecordedVersion) {
  // A development build still numbered 1.1.0, after 1.1.0 ran.
  const MigrationStep step{"step", "1.2.0", kAllPlatforms, nullptr};
  EXPECT_FALSE(Applies(step, kLinux, "1.1.0", "1.1.0"));
  EXPECT_TRUE(Applies(step, kLinux, "", "1.1.0"));
  EXPECT_FALSE(Applies(step, kLinux, "1.1.0", "1.0.0"));  // downgraded
}

TEST(MigrationStepsTest, TheSteps) {
  const auto steps = MigrationSteps();
  ASSERT_EQ(steps.size(), 5u);
  EXPECT_EQ(steps[0].before, "1.1.0");  // the link of 1.0.0
  EXPECT_EQ(steps[0].platforms, kLinux);
  EXPECT_EQ(steps[1].before, "1.2.0");  // auto_commit_chars
  EXPECT_EQ(steps[1].platforms, kAllPlatforms);
  EXPECT_EQ(steps[2].before, "1.4.0");  // Mozc's history before 1.4.0
  EXPECT_EQ(steps[2].platforms, kLinux);
  EXPECT_EQ(steps[3].before, "1.4.0");
  EXPECT_EQ(steps[3].platforms, kWindows);
  EXPECT_EQ(steps[4].before, "1.4.0");  // zenz's learning before 1.4.0
  EXPECT_EQ(steps[4].platforms, kAllPlatforms);
}

class ZenMigrationTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = sfs::path(::testing::TempDir()) /
            ::testing::UnitTest::GetInstance()->current_test_info()->name();
    sfs::remove_all(root_);
    sfs::create_directories(zen_dir());
  }
  void TearDown() override { sfs::remove_all(root_); }

  sfs::path zen_dir() const { return root_ / "mozc-zen"; }
  MigrationContext context() const { return {.zen_dir = zen_dir().string()}; }
  void SetLastVersion(const std::string& version) {
    std::ofstream(zen_dir() / "last_version") << version << "\n";
  }
  std::string last_version() const { return LastVersion(zen_dir().string()); }

  sfs::path root_;
};

TEST_F(ZenMigrationTest, StepsRunInOrder) {
  std::vector<std::string> ran;
  const auto step = [&](std::string name, std::string before,
                        unsigned platforms) {
    return MigrationStep{name, before, platforms,
                         [&ran, name](const MigrationContext&) {
                           ran.push_back(name);
                           return true;
                         }};
  };
  const std::vector<MigrationStep> steps = {
      step("a", "1.2.0", kAllPlatforms),
      step("b", "1.1.0", kAllPlatforms),  // done already
      step("c", "1.3.0", kLinux),         // other platform
      step("d", "1.3.0", kWindows),
  };
  SetLastVersion("1.1.0");
  EXPECT_TRUE(RunMigrations(context(), "1.3.0", steps, kWindows));
  EXPECT_EQ(ran, (std::vector<std::string>{"a", "d"}));
  EXPECT_EQ(last_version(), "1.3.0");

  // Recorded: not again (also when the same version starts again).
  ran.clear();
  EXPECT_TRUE(RunMigrations(context(), "1.3.0", steps, kWindows));
  EXPECT_TRUE(ran.empty());
  EXPECT_EQ(last_version(), "1.3.0");
}

TEST_F(ZenMigrationTest, AFailureStopsAndIsTriedAgain) {
  std::vector<std::string> ran;
  bool fail = true;
  const std::vector<MigrationStep> steps = {
      {"a", "1.2.0", kAllPlatforms,
       [&](const MigrationContext&) {
         ran.push_back("a");
         return true;
       }},
      {"b", "1.2.0", kAllPlatforms,
       [&](const MigrationContext&) {
         ran.push_back("b");
         return !fail;
       }},
      {"c", "1.2.0", kAllPlatforms,
       [&](const MigrationContext&) {
         ran.push_back("c");
         return true;
       }},
  };
  SetLastVersion("1.1.0");
  EXPECT_FALSE(RunMigrations(context(), "1.2.0", steps, kLinux));
  EXPECT_EQ(ran, (std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(last_version(), "1.1.0");  // not rewritten

  // The next start runs them all again (they are idempotent).
  ran.clear();
  fail = false;
  EXPECT_TRUE(RunMigrations(context(), "1.2.0", steps, kLinux));
  EXPECT_EQ(ran, (std::vector<std::string>{"a", "b", "c"}));
  EXPECT_EQ(last_version(), "1.2.0");
}

TEST_F(ZenMigrationTest, RecordedOnEveryStart) {
  EXPECT_TRUE(RunMigrations(context(), "1.2.0", {}, kWindows));
  EXPECT_EQ(last_version(), "1.2.0");
  EXPECT_TRUE(RunMigrations(context(), "1.2.1", {}, kWindows));
  EXPECT_EQ(last_version(), "1.2.1");
  std::ifstream in(zen_dir() / "last_version");
  std::string text((std::istreambuf_iterator<char>(in)), {});
  EXPECT_EQ(text, "1.2.1\n");  // as on Linux
  EXPECT_FALSE(sfs::exists(zen_dir() / "last_version.tmp"));
}

TEST_F(ZenMigrationTest, AnUnwritableRecordIsTriedAgain) {
  sfs::create_directories(zen_dir() / "last_version.tmp" / "x");
  EXPECT_FALSE(RunMigrations(context(), "1.2.0", {}, kWindows));
  EXPECT_TRUE(last_version().empty());
  sfs::remove_all(zen_dir() / "last_version.tmp");
  EXPECT_TRUE(RunMigrations(context(), "1.2.0", {}, kWindows));
  EXPECT_EQ(last_version(), "1.2.0");
}

// The real steps, on Windows (no Mozc profile beside Mozc Zen's).
class WindowsMigrationTest : public ZenMigrationTest {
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
  bool Run(const std::string& version = "1.2.0") {
    return RunMigrations(context(), version, MigrationSteps(), kWindows);
  }
};

TEST_F(WindowsMigrationTest, The80OfNoRecordIsReset) {
  // 1.0.0 and 1.1.0 recorded nothing on Windows.
  WriteConfig(80);
  EXPECT_TRUE(Run());
  EXPECT_FALSE(ReadConfig().zen_config().has_auto_commit_chars());
  EXPECT_EQ(ReadConfig().zen_config().auto_commit_chars(), 40);
  EXPECT_EQ(ReadConfig().zen_config().hold_ms(), 300);
  EXPECT_EQ(last_version(), "1.2.0");
  EXPECT_FALSE(sfs::exists(sfs::path(config_path()).concat(".tmp")));
}

TEST_F(WindowsMigrationTest, AlsoInADevelopmentBuildOf110) {
  // The running version is not yet bumped: no record still migrates.
  WriteConfig(80);
  EXPECT_TRUE(Run("1.1.0"));
  EXPECT_FALSE(ReadConfig().zen_config().has_auto_commit_chars());
  EXPECT_EQ(last_version(), "1.1.0");
}

TEST_F(WindowsMigrationTest, OtherValuesAreKept) {
  WriteConfig(60);
  EXPECT_TRUE(Run());
  EXPECT_EQ(ReadConfig().zen_config().auto_commit_chars(), 60);
  EXPECT_EQ(last_version(), "1.2.0");
}

TEST_F(WindowsMigrationTest, OnlyOnce) {
  WriteConfig(80);
  EXPECT_TRUE(Run());
  WriteConfig(80);  // chosen since
  EXPECT_TRUE(Run());
  EXPECT_TRUE(Run("1.3.0"));
  EXPECT_EQ(ReadConfig().zen_config().auto_commit_chars(), 80);
  EXPECT_EQ(last_version(), "1.3.0");
}

TEST_F(WindowsMigrationTest, Idempotent) {
  // A step run again (after a later one failed) changes nothing more.
  WriteConfig(80);
  const MigrationStep& step = MigrationSteps()[1];
  EXPECT_TRUE(step.run(context()));
  const std::string once = ReadConfig().SerializeAsString();
  EXPECT_TRUE(step.run(context()));
  EXPECT_EQ(ReadConfig().SerializeAsString(), once);
}

TEST_F(WindowsMigrationTest, FirstInstallNeedsNothing) {
  EXPECT_TRUE(Run());
  EXPECT_FALSE(sfs::exists(config_path()));
  EXPECT_EQ(last_version(), "1.2.0");
}

TEST_F(WindowsMigrationTest, TheLinuxStepIsSkipped) {
  // A link to elsewhere is the user's, and the link step is Linux's.
  std::ofstream(root_ / "shared.db") << "shared";
  sfs::create_symlink(root_ / "shared.db", zen_dir() / "user_dictionary.db");
  EXPECT_TRUE(Run());
  EXPECT_TRUE(sfs::is_symlink(zen_dir() / "user_dictionary.db"));
}

TEST_F(WindowsMigrationTest, AFailureIsTriedAgain) {
  WriteConfig(80);
  const sfs::path tmp = sfs::path(config_path()).concat(".tmp");
  sfs::create_directories(tmp / "x");
  EXPECT_FALSE(Run());
  EXPECT_TRUE(last_version().empty());
  EXPECT_EQ(ReadConfig().zen_config().auto_commit_chars(), 80);
  sfs::remove_all(tmp);
  EXPECT_TRUE(Run());
  EXPECT_FALSE(ReadConfig().zen_config().has_auto_commit_chars());
  EXPECT_EQ(last_version(), "1.2.0");
}

TEST_F(WindowsMigrationTest, Utf8Paths) {
  // Profile paths are UTF-8 (a Japanese user name, on Windows).
  const sfs::path dir = root_ / u8"ゆーざ";
  sfs::create_directories(dir);
  {
    config::Config config;
    config.mutable_zen_config()->set_auto_commit_chars(80);
    std::ofstream out(dir / "config1.db", std::ios::binary);
    ASSERT_TRUE(config.SerializeToOstream(&out));
  }
  const std::u8string u8 = dir.u8string();
  const std::string utf8(u8.begin(), u8.end());
  EXPECT_TRUE(
      RunMigrations({.zen_dir = utf8}, "1.2.0", MigrationSteps(), kWindows));
  EXPECT_EQ(LastVersion(utf8), "1.2.0");
  config::Config config;
  std::ifstream in(dir / "config1.db", std::ios::binary);
  ASSERT_TRUE(config.ParseFromIstream(&in));
  EXPECT_FALSE(config.zen_config().has_auto_commit_chars());
}


// Mozc's history before 1.4.0 is cleared once (zen_migration.cc), and
// zenz's learning is moved aside once (its format changed in 1.4.0, not
// converted); the user dictionary and the settings are kept.
class LearningResetTest : public ZenMigrationTest {
 protected:
  void Touch(const char* name) { std::ofstream(zen_dir() / name) << "x"; }
  bool Exists(const char* name) const { return sfs::exists(zen_dir() / name); }
  bool Run(Platforms platform, const std::string& version = "1.4.0") {
    return RunMigrations(context(), version, MigrationSteps(), platform);
  }
  bool MozcRequested() const {
    return ClearMozcHistoryRequested(zen_dir().string());
  }
};

TEST_F(LearningResetTest, LinuxLeavesARequestForMozcHistoryOnly) {
  SetLastVersion("1.3.1");
  Touch("zen_learning.db");
  EXPECT_TRUE(Run(kLinux));
  EXPECT_TRUE(MozcRequested());
  // Not the request that clears zenz's learning too.
  EXPECT_FALSE(ClearHistoryRequested(zen_dir().string()));
  // zenz's learning of 1.3.x is kept beside, not read any more.
  EXPECT_FALSE(Exists("zen_learning.db"));
  EXPECT_TRUE(Exists("zen_learning.db.pre-1.4.0"));
  EXPECT_EQ(last_version(), "1.4.0");
}

TEST_F(LearningResetTest, LinuxOnlyOnce) {
  SetLastVersion("1.3.1");
  ASSERT_TRUE(Run(kLinux));
  // The engine took it; the next start asks nothing.
  sfs::remove(zen_dir() / "clear_mozc_history_request");
  EXPECT_TRUE(Run(kLinux));
  EXPECT_FALSE(MozcRequested());
  // Also not for a later version.
  EXPECT_TRUE(Run(kLinux, "1.4.1"));
  EXPECT_FALSE(MozcRequested());
}

TEST_F(LearningResetTest, NotForAProfileAfterThat) {
  SetLastVersion("1.4.0");
  EXPECT_TRUE(Run(kLinux, "1.4.1"));
  EXPECT_FALSE(MozcRequested());
  EXPECT_TRUE(Run(kWindows, "1.4.1"));
}

// A test build of 1.3.2 (never released) has no prediction-only entries
// either: updating to 1.4.0 clears Mozc's history once more.
TEST_F(LearningResetTest, AlsoForTheTestBuildOf132) {
  SetLastVersion("1.3.2");
  EXPECT_TRUE(Run(kLinux));
  EXPECT_TRUE(MozcRequested());
}

TEST_F(LearningResetTest, WindowsRemovesMozcHistoryFilesOnly) {
  SetLastVersion("1.3.0");
  for (const char* name : {"history.db", "segment.db", "boundary.db",
                           "zen_learning.db", "config1.db",
                           "user_dictionary.db"}) {
    Touch(name);
  }
  EXPECT_TRUE(Run(kWindows));
  EXPECT_FALSE(Exists("history.db"));
  EXPECT_FALSE(Exists("segment.db"));
  EXPECT_FALSE(Exists("boundary.db"));
  // zenz's learning is moved aside; the settings and the user dictionary
  // are kept.
  EXPECT_FALSE(Exists("zen_learning.db"));
  EXPECT_TRUE(Exists("zen_learning.db.pre-1.4.0"));
  EXPECT_TRUE(Exists("config1.db"));
  EXPECT_TRUE(Exists("user_dictionary.db"));
  EXPECT_EQ(last_version(), "1.4.0");
}

TEST_F(LearningResetTest, WindowsOnlyOnceAndSafeWithoutFiles) {
  // No record (1.0.0, 1.1.0): and no files yet.
  EXPECT_TRUE(Run(kWindows));
  // Learned since; the next start keeps it.
  Touch("history.db");
  Touch("zen_learning.db");
  EXPECT_TRUE(Run(kWindows));
  EXPECT_TRUE(Exists("history.db"));
  EXPECT_TRUE(Exists("zen_learning.db"));  // of 1.4.0: kept
}

}  // namespace
}  // namespace zen
}  // namespace mozc
