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

#ifndef MOZC_ZEN_HOLD_KEYS_H_
#define MOZC_ZEN_HOLD_KEYS_H_

// The keys of Mozc Zen that act when held: Space records speech while held
// (voice input), Tab accepts the completion shown when held, and right Shift
// shows the other form of the composition while held (the peek; Enter
// commits it). A short press of Space or Tab is held back and sent as the
// key on its release, or before another key that comes first.
//
// A state machine without side effects, shared by the frontends (fcitx5,
// the Windows TIP): a frontend tells it the key events, the end of the hold
// time and the end of a recognition, and does what it returns (Effects).
// Which keys they are (the settings, the modifiers) and the hold time are
// the frontend's.
//
// T1: keys act in the order they were pressed. A key event that comes
// while a recording is being recognized waits for its text: the frontend
// keeps it (Keep()) and sends the kept events again, in order, after the
// text (OnRecognized()), each as if it came then. So Enter commits the text
// too, and the characters typed on come after it.

#include <cstdint>
#include <vector>

namespace mozc {
namespace zen {

class HoldKeys {
 public:
  enum class Key {
    kOther,
    kVoice,       // the voice key (Space) without modifiers
    kCompletion,  // the completion key (Tab) without modifiers
    kPeek,        // the peek key (right Shift)
    kEnter,       // Enter: commits the peek
  };
  enum class Timer { kVoice, kCompletion };

  // What the frontend knows when the event comes.
  struct Context {
    bool ime_on = true;                 // not direct input
    bool voice_available = false;       // a voice engine to record with
    bool completion_available = false;  // a completion is shown
    bool peek_available = false;        // the composition has another form
    // A candidate window opened with Space is shown (the conversion's, or
    // the whole-sentence predictions of live conversion; not the
    // suggestions shown while typing): the voice key is the plain key, and
    // its repeats go through the candidates.
    bool choosing_candidate = false;
  };

  // What the frontend does, in this order.
  struct Effects {
    std::vector<Timer> stop_timers;
    bool cancel_voice = false;  // stop recording and drop it
    // Keys held back, sent now as presses (with their releases when
    // `taps_release`), before the key of the event.
    std::vector<Key> taps;
    bool taps_release = false;
    bool start_voice = false;   // start recording (if it fails: CancelVoice())
    bool finish_voice = false;  // stop recording and recognize it
    std::vector<Timer> start_timers;  // the hold time from now
    bool accept_completion = false;   // insert the completion
    bool commit_peek = false;         // commit the composition's other form
    bool redraw = false;              // listening or peeking changed
    // The key of the event goes no further (not to the converter).
    bool consumed = false;
  };

  Effects OnKey(Key key, bool release, const Context& context);
  Effects OnTimer(Timer timer, const Context& context);
  // The recognition asked for by finish_voice has ended: the frontend
  // inserts its text, then sends the events it kept (T1) again.
  void OnRecognized();

  // T1: whether a key event that comes now waits for the recognized text.
  // A press does while a recording is being recognized; a release does if
  // its press waited (a key pressed before goes on as usual). `id` tells
  // the keys apart (the keycode).
  bool Waits(uint32_t id, bool release) const;
  // The frontend keeps an event that Waits().
  void Keep(uint32_t id, bool release);
  // Drops what goes on with the voice key / the completion key (focus out,
  // reset).
  Effects CancelVoice();
  Effects CancelCompletion();

  // The microphone is shown: recording after the hold time, or recognizing.
  bool listening() const {
    return voice_ == Voice::kTalking || voice_ == Voice::kRecognizing;
  }
  // The voice key has been released and its recording is being recognized.
  bool recognizing() const { return voice_ == Voice::kRecognizing; }
  bool peeking() const { return peeking_; }
  // The voice key is down and held back (before or after the hold time).
  bool holding_voice() const {
    return voice_ == Voice::kPressed || voice_ == Voice::kTalking;
  }
  // The completion key is down and held back (before or after accepting).
  bool holding_completion() const { return completion_ != Completion::kIdle; }

 private:
  enum class Voice { kIdle, kPressed, kTalking, kRecognizing };
  enum class Completion { kIdle, kPressed, kAccepted };

  // Each sets effects.consumed when the key goes no further.
  void VoiceKey(Key key, bool release, const Context& context,
                Effects& effects);
  void CompletionKey(Key key, bool release, const Context& context,
                     Effects& effects);
  void PeekKey(Key key, bool release, const Context& context,
               Effects& effects);

  Voice voice_ = Voice::kIdle;
  Completion completion_ = Completion::kIdle;
  bool peeking_ = false;
  // The keys whose presses were kept (T1): their releases are kept too.
  std::vector<uint32_t> kept_down_;
};

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_HOLD_KEYS_H_
