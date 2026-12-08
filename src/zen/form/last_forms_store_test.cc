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

#include "zen/form/last_forms_store.h"

#include <string>

#include "base/file_util.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "zen/form/form_layer.h"

namespace mozc::zen::form {
namespace {

TEST(LastFormsStoreTest, OnlyChoicesMoveTheLastForm) {
  LastFormsStore store;
  EXPECT_EQ(store.Get().Get(FormGroup::kDigit), Width::kHalf);
  store.Choose(FormGroup::kDigit, Width::kFull);
  EXPECT_EQ(store.Get().Get(FormGroup::kDigit), Width::kFull);
  // The evidence rule: a tie keeps the form, more wins turn it.
  store.Choose(FormGroup::kDigit, Width::kHalf);
  EXPECT_EQ(store.Get().Get(FormGroup::kDigit), Width::kFull);
  store.Choose(FormGroup::kDigit, Width::kHalf);
  EXPECT_EQ(store.Get().Get(FormGroup::kDigit), Width::kHalf);
  // Other groups are not touched.
  EXPECT_EQ(store.Get().Get(FormGroup::kJapanesePunct), Width::kFull);
  EXPECT_EQ(store.Get().Get(FormGroup::kKatakana), Width::kFull);
}

TEST(LastFormsStoreTest, SavedLoadedAndCleared) {
  const auto dir = testing::MakeTempDirectoryOrDie();
  const std::string path = FileUtil::JoinPath(dir.path(), "last_forms");
  LastFormsStore store;
  store.Choose(FormGroup::kAlphabet, Width::kFull);
  store.Choose(FormGroup::kAlphabet, Width::kFull);
  store.Choose(FormGroup::kAlphabet, Width::kHalf);
  ASSERT_TRUE(store.Save(path));
  LastFormsStore loaded;
  loaded.Load(path);
  EXPECT_EQ(loaded.Get().Get(FormGroup::kAlphabet), Width::kFull);
  loaded.Choose(FormGroup::kAlphabet, Width::kHalf);  // 2 : 2, a tie
  EXPECT_EQ(loaded.Get().Get(FormGroup::kAlphabet), Width::kFull);
  loaded.Choose(FormGroup::kAlphabet, Width::kHalf);
  EXPECT_EQ(loaded.Get().Get(FormGroup::kAlphabet), Width::kHalf);
  loaded.Clear();
  EXPECT_EQ(loaded.Get().Get(FormGroup::kAlphabet), Width::kHalf);
  loaded.Load("/nonexistent/last_forms");
  EXPECT_EQ(loaded.Get().Get(FormGroup::kDigit), Width::kHalf);
}

}  // namespace
}  // namespace mozc::zen::form
