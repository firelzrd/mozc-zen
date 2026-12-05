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

#include <filesystem>
#include <string>

#include "testing/gunit.h"

namespace mozc {
namespace zen {
namespace {

namespace sfs = std::filesystem;

class ZenHistoryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = sfs::path(::testing::TempDir()) /
           ::testing::UnitTest::GetInstance()->current_test_info()->name();
    sfs::remove_all(dir_);
    sfs::create_directories(dir_);
  }
  void TearDown() override { sfs::remove_all(dir_); }

  std::string dir() const { return dir_.string(); }

 private:
  sfs::path dir_;
};

TEST_F(ZenHistoryTest, NothingWithoutARequest) {
  int cleared = 0;
  EXPECT_FALSE(ClearHistoryRequested(dir()));
  EXPECT_FALSE(ApplyClearHistoryRequest(dir(), [&] {
    ++cleared;
    return true;
  }));
  EXPECT_EQ(cleared, 0);
}

TEST_F(ZenHistoryTest, ARequestIsAppliedOnce) {
  ASSERT_TRUE(RequestClearHistory(dir()));
  EXPECT_TRUE(ClearHistoryRequested(dir()));
  int cleared = 0;
  auto clear = [&] {
    ++cleared;
    return true;
  };
  EXPECT_TRUE(ApplyClearHistoryRequest(dir(), clear));
  EXPECT_EQ(cleared, 1);
  EXPECT_FALSE(ClearHistoryRequested(dir()));
  EXPECT_FALSE(ApplyClearHistoryRequest(dir(), clear));
  EXPECT_EQ(cleared, 1);
  // Nothing of the request is left in the profile.
  EXPECT_TRUE(sfs::is_empty(dir()));
}

TEST_F(ZenHistoryTest, AFailedClearIsTriedAgain) {
  ASSERT_TRUE(RequestClearHistory(dir()));
  EXPECT_FALSE(ApplyClearHistoryRequest(dir(), [] { return false; }));
  EXPECT_TRUE(ClearHistoryRequested(dir()));
  int cleared = 0;
  EXPECT_TRUE(ApplyClearHistoryRequest(dir(), [&] {
    ++cleared;
    return true;
  }));
  EXPECT_EQ(cleared, 1);
  EXPECT_FALSE(ClearHistoryRequested(dir()));
}

TEST_F(ZenHistoryTest, ARequestMadeWhileClearingIsKeptForTheNextCall) {
  ASSERT_TRUE(RequestClearHistory(dir()));
  int cleared = 0;
  EXPECT_TRUE(ApplyClearHistoryRequest(dir(), [&] {
    ++cleared;
    // The settings tool asks again while the engine clears.
    EXPECT_TRUE(RequestClearHistory(dir()));
    return true;
  }));
  EXPECT_EQ(cleared, 1);
  EXPECT_TRUE(ClearHistoryRequested(dir()));
  EXPECT_TRUE(ApplyClearHistoryRequest(dir(), [&] {
    ++cleared;
    return true;
  }));
  EXPECT_EQ(cleared, 2);
  EXPECT_FALSE(ClearHistoryRequested(dir()));
}

TEST_F(ZenHistoryTest, MozcHistoryOnlyIsARequestOfItsOwn) {
  ASSERT_TRUE(RequestClearMozcHistory(dir()));
  EXPECT_TRUE(ClearMozcHistoryRequested(dir()));
  // Not the request that clears zenz's learning too.
  EXPECT_FALSE(ClearHistoryRequested(dir()));
  int all = 0;
  EXPECT_FALSE(ApplyClearHistoryRequest(dir(), [&] {
    ++all;
    return true;
  }));
  EXPECT_EQ(all, 0);
  int mozc = 0;
  EXPECT_TRUE(ApplyClearMozcHistoryRequest(dir(), [&] {
    ++mozc;
    return true;
  }));
  EXPECT_EQ(mozc, 1);
  EXPECT_FALSE(ClearMozcHistoryRequested(dir()));
  EXPECT_TRUE(sfs::is_empty(dir()));
  // And a failed one is tried again.
  ASSERT_TRUE(RequestClearMozcHistory(dir()));
  EXPECT_FALSE(ApplyClearMozcHistoryRequest(dir(), [] { return false; }));
  EXPECT_TRUE(ClearMozcHistoryRequested(dir()));
}

TEST_F(ZenHistoryTest, NoRequestWithoutTheProfile) {
  EXPECT_FALSE(RequestClearHistory((sfs::path(dir()) / "missing").string()));
}

}  // namespace
}  // namespace zen
}  // namespace mozc
