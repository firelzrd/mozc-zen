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


#include "zen/peek.h"

#include <optional>

#include "protocol/commands.pb.h"
#include "testing/gunit.h"

namespace mozc {
namespace zen {
namespace {

commands::Output Composing(const char* key, const char* value) {
  commands::Output output;
  commands::Preedit::Segment* segment =
      output.mutable_preedit()->add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_key(key);
  segment->set_value(value);
  return output;
}

void AddCandidate(commands::Output& output, const char* key,
                  const char* value, int id) {
  commands::CandidateWord* candidate =
      output.mutable_all_candidate_words()->add_candidates();
  candidate->set_key(key);
  candidate->set_value(value);
  candidate->set_id(id);
}

TEST(PeekTest, LiveConversionAlwaysPeeksAtTheReading) {
  // A conversion shown.
  std::optional<Peek> peek = PeekOf(Composing("はし", "橋"), true);
  ASSERT_TRUE(peek.has_value());
  EXPECT_EQ(peek->text, "はし");
  EXPECT_EQ(peek->commit, commands::SessionCommand::COMMIT_PEEK);

  // Kana shown (e.g. left so by zenz): still the reading, never a
  // conversion, whatever the candidates.
  commands::Output kana = Composing("はし", "はし");
  AddCandidate(kana, "はし", "橋", 3);
  peek = PeekOf(kana, true);
  ASSERT_TRUE(peek.has_value());
  EXPECT_EQ(peek->text, "はし");
  EXPECT_EQ(peek->commit, commands::SessionCommand::COMMIT_PEEK);
}

TEST(PeekTest, WithoutLiveConversionPeeksAtTheConversion) {
  commands::Output kana = Composing("はし", "はし");
  AddCandidate(kana, "はし", "はし", 1);
  AddCandidate(kana, "はし", "橋", 3);
  const std::optional<Peek> peek = PeekOf(kana, false);
  ASSERT_TRUE(peek.has_value());
  EXPECT_EQ(peek->text, "橋");
  EXPECT_EQ(peek->commit, commands::SessionCommand::SUBMIT_CANDIDATE);
  EXPECT_EQ(peek->candidate_id, 3);
  EXPECT_FALSE(PeekOf(Composing("はし", "はし"), false).has_value());
}

TEST(PeekTest, TheReadingWhileSelectingOnlyWithLiveConversion) {
  commands::Output output = Composing("はし", "橋");
  output.mutable_preedit()->mutable_segment(0)->set_annotation(
      commands::Preedit::Segment::HIGHLIGHT);
  const std::optional<Peek> peek = PeekOf(output, true);
  ASSERT_TRUE(peek.has_value());
  EXPECT_EQ(peek->text, "はし");
  EXPECT_EQ(peek->commit, commands::SessionCommand::COMMIT_PEEK);
  EXPECT_FALSE(PeekOf(output, false).has_value());
}

TEST(PeekTest, ReadPeekReadsWhatTheServerPut) {
  commands::Output output;
  EXPECT_FALSE(ReadPeek(output).has_value());
  output.mutable_zen_peek()->set_text("はし");
  output.mutable_zen_peek()->set_commit(
      commands::SessionCommand::COMMIT_PEEK);
  const std::optional<Peek> peek = ReadPeek(output);
  ASSERT_TRUE(peek.has_value());
  EXPECT_EQ(peek->text, "はし");
  EXPECT_EQ(peek->commit, commands::SessionCommand::COMMIT_PEEK);
}

TEST(PeekTest, ChoosingCandidateIsAWindowOpenedWithSpace) {
  commands::CandidateWindow window;
  window.set_category(commands::SUGGESTION);
  EXPECT_FALSE(ChoosingCandidate(window));
  window.set_category(commands::PREDICTION);
  EXPECT_TRUE(ChoosingCandidate(window));
  window.set_category(commands::CONVERSION);
  EXPECT_TRUE(ChoosingCandidate(window));
}

}  // namespace
}  // namespace zen
}  // namespace mozc
