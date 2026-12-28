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

#include "zen/hold_keys.h"

#include "testing/gmock.h"
#include "testing/gunit.h"

namespace mozc {
namespace zen {
namespace {

using Key = HoldKeys::Key;
using Timer = HoldKeys::Timer;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

HoldKeys::Context Ready() {
  return {.ime_on = true,
          .voice_available = true,
          .completion_available = true,
          .peek_available = true};
}

TEST(HoldKeysTest, HoldingTheVoiceKeyRecordsUntilTheRelease) {
  HoldKeys keys;
  HoldKeys::Effects e = keys.OnKey(Key::kVoice, false, Ready());
  EXPECT_TRUE(e.consumed);
  EXPECT_TRUE(e.start_voice);  // from the press: the beginning is kept
  EXPECT_THAT(e.start_timers, ElementsAre(Timer::kVoice));
  EXPECT_FALSE(keys.listening());
  // Repeats while held are swallowed.
  e = keys.OnKey(Key::kVoice, false, Ready());
  EXPECT_TRUE(e.consumed);
  EXPECT_FALSE(e.start_voice);
  // The hold time: the microphone shows.
  e = keys.OnTimer(Timer::kVoice, Ready());
  EXPECT_TRUE(e.redraw);
  EXPECT_TRUE(keys.listening());
  e = keys.OnKey(Key::kVoice, false, Ready());
  EXPECT_TRUE(e.consumed);
  // Released: recognized.
  e = keys.OnKey(Key::kVoice, true, Ready());
  EXPECT_TRUE(e.consumed);
  EXPECT_TRUE(e.finish_voice);
  EXPECT_TRUE(keys.listening());
  EXPECT_TRUE(keys.recognizing());
  keys.OnRecognized();
  EXPECT_FALSE(keys.listening());
  EXPECT_FALSE(keys.recognizing());
}

TEST(HoldKeysTest, ATapOfTheVoiceKeyIsTheKeyOnItsRelease) {
  HoldKeys keys;
  keys.OnKey(Key::kVoice, false, Ready());
  const HoldKeys::Effects e = keys.OnKey(Key::kVoice, true, Ready());
  EXPECT_TRUE(e.consumed);
  EXPECT_TRUE(e.cancel_voice);
  EXPECT_THAT(e.stop_timers, ElementsAre(Timer::kVoice));
  EXPECT_THAT(e.taps, ElementsAre(Key::kVoice));
  EXPECT_TRUE(e.taps_release);
  // The timer, had it fired anyway, does nothing.
  EXPECT_FALSE(keys.OnTimer(Timer::kVoice, Ready()).redraw);
}

TEST(HoldKeysTest, AnotherKeyBeforeTheHoldSendsTheVoiceKeyFirst) {
  HoldKeys keys;
  keys.OnKey(Key::kVoice, false, Ready());
  const HoldKeys::Effects e = keys.OnKey(Key::kOther, false, Ready());
  EXPECT_FALSE(e.consumed);  // the other key goes on after the tap
  EXPECT_TRUE(e.cancel_voice);
  EXPECT_THAT(e.taps, ElementsAre(Key::kVoice));
  EXPECT_FALSE(e.taps_release);
  // The voice key's release later is not ours any more.
  EXPECT_FALSE(keys.OnKey(Key::kVoice, true, Ready()).consumed);
}

TEST(HoldKeysTest, TheVoiceKeyIsUsualWithoutVoiceOrWhenTheImeIsOff) {
  HoldKeys keys;
  HoldKeys::Context off = Ready();
  off.ime_on = false;
  EXPECT_FALSE(keys.OnKey(Key::kVoice, false, off).consumed);
  HoldKeys::Context no_voice = Ready();
  no_voice.voice_available = false;
  EXPECT_FALSE(keys.OnKey(Key::kVoice, false, no_voice).consumed);
  EXPECT_FALSE(keys.OnKey(Key::kVoice, true, no_voice).consumed);
}

TEST(HoldKeysTest, HoldingTheCompletionKeyAcceptsTheCompletion) {
  HoldKeys keys;
  HoldKeys::Effects e = keys.OnKey(Key::kCompletion, false, Ready());
  EXPECT_TRUE(e.consumed);
  EXPECT_THAT(e.start_timers, ElementsAre(Timer::kCompletion));
  e = keys.OnTimer(Timer::kCompletion, Ready());
  EXPECT_TRUE(e.accept_completion);
  // Repeats and the release are swallowed.
  EXPECT_TRUE(keys.OnKey(Key::kCompletion, false, Ready()).consumed);
  e = keys.OnKey(Key::kCompletion, true, Ready());
  EXPECT_TRUE(e.consumed);
  EXPECT_THAT(e.taps, IsEmpty());
}

TEST(HoldKeysTest, ATapOfTheCompletionKeyIsTheKey) {
  HoldKeys keys;
  keys.OnKey(Key::kCompletion, false, Ready());
  HoldKeys::Effects e = keys.OnKey(Key::kCompletion, true, Ready());
  EXPECT_THAT(e.taps, ElementsAre(Key::kCompletion));
  EXPECT_TRUE(e.taps_release);
  // Without a completion the key is not held back at all.
  HoldKeys::Context none = Ready();
  none.completion_available = false;
  EXPECT_FALSE(keys.OnKey(Key::kCompletion, false, none).consumed);
  // Before the hold time another key sends it first.
  keys.OnKey(Key::kCompletion, false, Ready());
  e = keys.OnKey(Key::kOther, false, Ready());
  EXPECT_FALSE(e.consumed);
  EXPECT_THAT(e.taps, ElementsAre(Key::kCompletion));
  EXPECT_FALSE(e.taps_release);
}

TEST(HoldKeysTest, TheCompletionIsNotAcceptedIfItIsGone) {
  HoldKeys keys;
  keys.OnKey(Key::kCompletion, false, Ready());
  HoldKeys::Context gone = Ready();
  gone.completion_available = false;
  EXPECT_FALSE(keys.OnTimer(Timer::kCompletion, gone).accept_completion);
}

TEST(HoldKeysTest, PeekingWhileTheKeyIsHeld) {
  HoldKeys keys;
  HoldKeys::Effects e = keys.OnKey(Key::kPeek, false, Ready());
  EXPECT_FALSE(e.consumed);  // the modifier goes on to the converter
  EXPECT_TRUE(e.redraw);
  EXPECT_TRUE(keys.peeking());
  e = keys.OnKey(Key::kPeek, true, Ready());
  EXPECT_TRUE(e.redraw);
  EXPECT_FALSE(keys.peeking());
  // Nothing to show: no peek.
  HoldKeys::Context none = Ready();
  none.peek_available = false;
  EXPECT_FALSE(keys.OnKey(Key::kPeek, false, none).redraw);
  EXPECT_FALSE(keys.peeking());
}

TEST(HoldKeysTest, EnterWhilePeekingCommitsWhatIsShown) {
  HoldKeys keys;
  keys.OnKey(Key::kPeek, false, Ready());
  const HoldKeys::Effects e = keys.OnKey(Key::kEnter, false, Ready());
  EXPECT_TRUE(e.consumed);
  EXPECT_TRUE(e.commit_peek);
  EXPECT_FALSE(keys.peeking());
}

TEST(HoldKeysTest, AnotherKeyWhilePeekingEndsThePeek) {
  HoldKeys keys;
  keys.OnKey(Key::kPeek, false, Ready());
  const HoldKeys::Effects e = keys.OnKey(Key::kOther, false, Ready());
  EXPECT_FALSE(e.consumed);  // Shift + the key, as usual
  EXPECT_TRUE(e.redraw);
  EXPECT_FALSE(keys.peeking());
}

TEST(HoldKeysTest, TheVoiceKeyGoesThroughTheConversionCandidates) {
  HoldKeys keys;
  HoldKeys::Context choosing = Ready();
  choosing.choosing_candidate = true;
  // The press, its repeats and the release all go on to the converter (each
  // press is the next candidate), and nothing records.
  for (int i = 0; i < 3; ++i) {
    const HoldKeys::Effects e = keys.OnKey(Key::kVoice, false, choosing);
    EXPECT_FALSE(e.consumed);
    EXPECT_FALSE(e.start_voice);
    EXPECT_THAT(e.start_timers, IsEmpty());
    EXPECT_FALSE(keys.holding_voice());
  }
  EXPECT_FALSE(keys.OnKey(Key::kVoice, true, choosing).consumed);
  EXPECT_FALSE(keys.listening());
  // Without the candidate window (e.g. only the suggestions shown), holding
  // records again.
  const HoldKeys::Effects e = keys.OnKey(Key::kVoice, false, Ready());
  EXPECT_TRUE(e.consumed);
  EXPECT_TRUE(e.start_voice);
}

TEST(HoldKeysTest, AHoldStartedBeforeTheCandidateWindowKeepsRecording) {
  HoldKeys keys;
  keys.OnKey(Key::kVoice, false, Ready());
  HoldKeys::Context choosing = Ready();
  choosing.choosing_candidate = true;
  // Its repeats stay swallowed.
  EXPECT_TRUE(keys.OnKey(Key::kVoice, false, choosing).consumed);
  EXPECT_TRUE(keys.OnTimer(Timer::kVoice, choosing).redraw);
  EXPECT_TRUE(keys.OnKey(Key::kVoice, true, choosing).finish_voice);
}

TEST(HoldKeysTest, CancellingDropsTheRecording) {
  HoldKeys keys;
  keys.OnKey(Key::kVoice, false, Ready());
  keys.OnTimer(Timer::kVoice, Ready());
  HoldKeys::Effects e = keys.CancelVoice();
  EXPECT_TRUE(e.cancel_voice);
  EXPECT_TRUE(e.redraw);
  EXPECT_FALSE(keys.listening());
  // Idle: only the timer is stopped.
  e = keys.CancelVoice();
  EXPECT_FALSE(e.cancel_voice);
  EXPECT_THAT(e.stop_timers, ElementsAre(Timer::kVoice));
  // The completion key's hold is dropped too.
  keys.OnKey(Key::kCompletion, false, Ready());
  e = keys.CancelCompletion();
  EXPECT_THAT(e.stop_timers, ElementsAre(Timer::kCompletion));
  EXPECT_FALSE(keys.OnKey(Key::kCompletion, true, Ready()).consumed);
}

}  // namespace
}  // namespace zen
}  // namespace mozc
