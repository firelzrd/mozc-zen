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

#include <cstdint>
#include <string>

#include "absl/container/flat_hash_set.h"
#include "absl/status/statusor.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace dictionary {
namespace {

using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

class UserDictionarySelectionTest : public testing::TestWithTempUserProfile {};

TEST_F(UserDictionarySelectionTest, FileNameIsInProfileDirectory) {
  EXPECT_EQ(GetDisabledUserDictionariesFileName(),
            FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                               "disabled_user_dictionaries"));
}

TEST_F(UserDictionarySelectionTest, Parse) {
  EXPECT_THAT(ParseDisabledUserDictionaryIds(""), IsEmpty());
  EXPECT_THAT(ParseDisabledUserDictionaryIds("# only a comment\n"), IsEmpty());
  EXPECT_THAT(ParseDisabledUserDictionaryIds(
                  "# header\n"
                  "1\n"
                  "  42  \r\n"
                  "\n"
                  "18446744073709551615 # max, with a comment\n"
                  "18446744073709551616\n"  // overflow
                  "-3\n"
                  "+4\n"
                  "5x\n"
                  "x\n"
                  "6 7\n"
                  "1\n"  // duplicate
                  "8"),  // no final newline
              UnorderedElementsAre(uint64_t{1}, uint64_t{42},
                                   UINT64_C(18446744073709551615), uint64_t{8}));
}

TEST_F(UserDictionarySelectionTest, SerializeRoundTrip) {
  const absl::flat_hash_set<uint64_t> ids = {3, 1, UINT64_C(1) << 63};
  const std::string content = SerializeDisabledUserDictionaryIds(ids);
  EXPECT_EQ(content.substr(content.find("\n1\n")),
            "\n1\n3\n9223372036854775808\n");  // sorted
  EXPECT_EQ(ParseDisabledUserDictionaryIds(content), ids);
  EXPECT_THAT(
      ParseDisabledUserDictionaryIds(SerializeDisabledUserDictionaryIds({})),
      IsEmpty());
}

TEST_F(UserDictionarySelectionTest, ReadAndWrite) {
  const std::string filename = GetDisabledUserDictionariesFileName();
  // Missing file: nothing disabled.
  EXPECT_THAT(ReadDisabledUserDictionaryIds(filename), IsEmpty());

  ASSERT_OK(WriteDisabledUserDictionaryIds(filename, {7, 9}));
  EXPECT_THAT(ReadDisabledUserDictionaryIds(filename),
              UnorderedElementsAre(uint64_t{7}, uint64_t{9}));
  // No temporary file is left.
  EXPECT_FALSE(FileUtil::FileExists(filename + ".tmp").ok());

  // Overwritten.
  ASSERT_OK(WriteDisabledUserDictionaryIds(filename, {}));
  EXPECT_THAT(ReadDisabledUserDictionaryIds(filename), IsEmpty());
  EXPECT_OK(FileUtil::FileExists(filename));

  // Written by hand.
  ASSERT_OK(FileUtil::SetContents(filename, "# mine\n12\nbad\n"));
  EXPECT_THAT(ReadDisabledUserDictionaryIds(filename),
              UnorderedElementsAre(uint64_t{12}));
}

}  // namespace
}  // namespace dictionary
}  // namespace mozc
