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

#include "engine/commit_record_forms.h"

#include <string>

#include "engine/commit_record.h"
#include "live/live_editor.h"
#include "testing/gunit.h"
#include "zen/form/form_layer.h"

namespace mozc::engine {
namespace {

using live::Writer;

TEST(CommitRecordFormsTest, FullWidthLettersAreCanonicalAndTheirFormKept) {
  CommitRecord record;
  record.shown.push_back({"あぎ", "ａｇｉ",
                          {Writer::kModel, Writer::kModel, Writer::kModel},
                          {}});
  record.committed.push_back({"あぎ", "ａｇｉ"});
  record.committed.push_back({"です", "です"});
  CanonicalizeForLearning(&record);
  EXPECT_EQ(record.shown[0].surface, "agi");
  EXPECT_EQ(record.shown[0].writer.size(), 3u);
  ASSERT_EQ(record.shown[0].forms.runs().size(), 1u);
  EXPECT_EQ(record.committed[0].surface, "agi");
  EXPECT_EQ(record.committed[0].forms, record.shown[0].forms);
  EXPECT_TRUE(record.committed[1].forms.empty());
  EXPECT_EQ(record.committed[1].surface, "です");
}

TEST(CommitRecordFormsTest, AHalfWidthVoicedKanaIsOneCharacterOfTheArrays) {
  CommitRecord record;
  // ｺ ﾝ ﾋ ﾟ ｭ ｰ ﾀ: the writers of the 7 characters.
  record.shown.push_back(
      {"こんぴゅーた", "ｺﾝﾋﾟｭｰﾀ",
       {Writer::kModel, Writer::kModel, Writer::kModel, Writer::kOther,
        Writer::kModel, Writer::kModel, Writer::kModel},
       {}});
  CanonicalizeForLearning(&record);
  EXPECT_EQ(record.shown[0].surface, "コンピュータ");
  ASSERT_EQ(record.shown[0].writer.size(), 6u);
  // ピ is from the writer of its first character (ﾋ).
  EXPECT_EQ(record.shown[0].writer[2], Writer::kModel);
  EXPECT_EQ(record.shown[0].writer[3], Writer::kModel);
  ASSERT_EQ(record.shown[0].forms.runs().size(), 1u);
  EXPECT_EQ(record.shown[0].forms.runs()[0].end, 6u);
}

TEST(CommitRecordFormsTest, ContextAndIdempotence) {
  CommitRecord record;
  record.history = {"１０００円", "です"};
  record.preceding_text = "ＡＢＣ";
  record.following = "ｱ";
  CanonicalizeForLearning(&record);
  EXPECT_EQ(record.history[0], "1000円");
  EXPECT_EQ(record.preceding_text, "ABC");
  CommitRecord again = record;
  CanonicalizeForLearning(&again);
  EXPECT_EQ(again.history, record.history);
  EXPECT_EQ(again.preceding_text, record.preceding_text);
}

}  // namespace
}  // namespace mozc::engine
