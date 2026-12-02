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

#include "zen/file_change_check.h"

#include <optional>

#include "testing/gunit.h"

namespace mozc {
namespace zen {
namespace {

TEST(FileChangeCheckTest, FirstReadIsAChange) {
  FileChangeCheck check;
  EXPECT_TRUE(check.ShouldRead(10));
  EXPECT_TRUE(check.Accept(10, "a"));
}

TEST(FileChangeCheckTest, NoFileAtFirstIsAChangeToo) {
  FileChangeCheck check;
  EXPECT_TRUE(check.ShouldRead(std::nullopt));
  EXPECT_TRUE(check.Accept(std::nullopt, std::nullopt));
}

TEST(FileChangeCheckTest, SettlesAfterOneConfirmingRead) {
  FileChangeCheck check;
  ASSERT_TRUE(check.Accept(10, "a"));
  // The first read is confirmed once (it may have raced a replacement).
  EXPECT_TRUE(check.ShouldRead(10));
  EXPECT_FALSE(check.Accept(10, "a"));
  // Then the same time means no read.
  EXPECT_FALSE(check.ShouldRead(10));
  EXPECT_FALSE(check.ShouldRead(10));
}

TEST(FileChangeCheckTest, NewTimeAndNewContents) {
  FileChangeCheck check;
  ASSERT_TRUE(check.Accept(10, "a"));
  ASSERT_FALSE(check.Accept(10, "a"));
  EXPECT_TRUE(check.ShouldRead(20));
  EXPECT_TRUE(check.Accept(20, "b"));
}

TEST(FileChangeCheckTest, NewTimeSameContentsIsNoChange) {
  FileChangeCheck check;
  ASSERT_TRUE(check.Accept(10, "a"));
  ASSERT_FALSE(check.Accept(10, "a"));
  EXPECT_TRUE(check.ShouldRead(20));
  EXPECT_FALSE(check.Accept(20, "a"));
}

// Two replacements within one tick of the file system's clock: the second
// keeps the time the first gave, and the confirming read finds it.
TEST(FileChangeCheckTest, ReplacementWithinTheSameTickIsFound) {
  FileChangeCheck check;
  ASSERT_TRUE(check.Accept(10, "a"));
  ASSERT_FALSE(check.Accept(10, "a"));
  ASSERT_TRUE(check.ShouldRead(20));
  ASSERT_TRUE(check.Accept(20, "b"));  // the first replacement
  // The second replacement, at the same time 20.
  EXPECT_TRUE(check.ShouldRead(20));
  EXPECT_TRUE(check.Accept(20, "c"));
  // Settled after a read that finds neither a new time nor new contents.
  EXPECT_TRUE(check.ShouldRead(20));
  EXPECT_FALSE(check.Accept(20, "c"));
  EXPECT_FALSE(check.ShouldRead(20));
}

TEST(FileChangeCheckTest, FailedReadIsRetriedAndKeepsTheOldContents) {
  FileChangeCheck check;
  ASSERT_TRUE(check.Accept(10, "a"));
  ASSERT_FALSE(check.Accept(10, "a"));
  ASSERT_TRUE(check.ShouldRead(20));
  check.Retry();  // the file was held by another process
  EXPECT_TRUE(check.ShouldRead(20));
  check.Retry();
  EXPECT_TRUE(check.ShouldRead(20));
  EXPECT_TRUE(check.Accept(20, "b"));
}

TEST(FileChangeCheckTest, RetryWithTheTimeUnchanged) {
  FileChangeCheck check;
  ASSERT_TRUE(check.Accept(10, "a"));
  ASSERT_FALSE(check.Accept(10, "a"));
  check.Retry();
  EXPECT_TRUE(check.ShouldRead(10));
  EXPECT_FALSE(check.Accept(10, "a"));
  EXPECT_FALSE(check.ShouldRead(10));
}

TEST(FileChangeCheckTest, FileRemovedAndCreatedAgain) {
  FileChangeCheck check;
  ASSERT_TRUE(check.Accept(10, "a"));
  ASSERT_FALSE(check.Accept(10, "a"));
  EXPECT_TRUE(check.ShouldRead(std::nullopt));
  EXPECT_TRUE(check.Accept(std::nullopt, std::nullopt));
  EXPECT_TRUE(check.ShouldRead(std::nullopt));  // confirming
  EXPECT_FALSE(check.Accept(std::nullopt, std::nullopt));
  EXPECT_FALSE(check.ShouldRead(std::nullopt));
  EXPECT_TRUE(check.ShouldRead(30));
  EXPECT_TRUE(check.Accept(30, "a"));
}

TEST(FileChangeCheckTest, EmptyFileDiffersFromNoFile) {
  FileChangeCheck check;
  ASSERT_TRUE(check.Accept(std::nullopt, std::nullopt));
  EXPECT_TRUE(check.Accept(10, ""));
  EXPECT_TRUE(check.Accept(20, std::nullopt));
}

}  // namespace
}  // namespace zen
}  // namespace mozc
