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

#include <algorithm>
#include <cstdint>

namespace mozc {
namespace zen {

HoldKeys::Effects HoldKeys::OnKey(Key key, bool release,
                                  const Context& context) {
  Effects effects;
  VoiceKey(key, release, context, effects);
  if (effects.consumed) return effects;
  CompletionKey(key, release, context, effects);
  if (effects.consumed) return effects;
  PeekKey(key, release, context, effects);
  return effects;
}

void HoldKeys::VoiceKey(Key key, bool release, const Context& context,
                        Effects& effects) {
  if (key != Key::kVoice) {
    if (voice_ == Voice::kPressed && !release) {
      // Another key before the hold time: the voice key was a tap.
      effects.stop_timers.push_back(Timer::kVoice);
      effects.cancel_voice = true;
      effects.taps.push_back(Key::kVoice);
      voice_ = Voice::kIdle;
    }
    return;
  }
  if (!release) {
    if (voice_ == Voice::kPressed || voice_ == Voice::kTalking) {
      effects.consumed = true;  // repeated while held
      return;
    }
    if (!context.ime_on || !context.voice_available ||
        context.choosing_candidate) {
      return;  // the key as usual
    }
    // Recording from the press keeps the beginning of the speech.
    effects.start_voice = true;
    effects.start_timers.push_back(Timer::kVoice);
    effects.consumed = true;
    voice_ = Voice::kPressed;
    return;
  }
  switch (voice_) {
    case Voice::kPressed:
      // Released before the hold time: a tap after all.
      effects.stop_timers.push_back(Timer::kVoice);
      effects.cancel_voice = true;
      effects.taps.push_back(Key::kVoice);
      effects.taps_release = true;
      effects.consumed = true;
      voice_ = Voice::kIdle;
      return;
    case Voice::kTalking:
      effects.stop_timers.push_back(Timer::kVoice);
      effects.finish_voice = true;
      effects.redraw = true;
      effects.consumed = true;
      voice_ = Voice::kRecognizing;
      return;
    default:
      return;
  }
}

void HoldKeys::CompletionKey(Key key, bool release, const Context& context,
                             Effects& effects) {
  if (key != Key::kCompletion) {
    if (completion_ == Completion::kPressed && !release) {
      // Another key before the hold time: the completion key was a tap.
      effects.stop_timers.push_back(Timer::kCompletion);
      effects.taps.push_back(Key::kCompletion);
      completion_ = Completion::kIdle;
    }
    return;
  }
  if (!release) {
    if (completion_ != Completion::kIdle) {
      effects.consumed = true;  // repeated while held
      return;
    }
    if (!context.completion_available) {
      return;  // nothing to accept: the key as usual
    }
    effects.start_timers.push_back(Timer::kCompletion);
    effects.consumed = true;
    completion_ = Completion::kPressed;
    return;
  }
  switch (completion_) {
    case Completion::kAccepted:
      effects.consumed = true;
      completion_ = Completion::kIdle;
      return;
    case Completion::kPressed:
      // Released before the hold time: a tap after all.
      effects.stop_timers.push_back(Timer::kCompletion);
      effects.taps.push_back(Key::kCompletion);
      effects.taps_release = true;
      effects.consumed = true;
      completion_ = Completion::kIdle;
      return;
    default:
      return;
  }
}

void HoldKeys::PeekKey(Key key, bool release, const Context& context,
                       Effects& effects) {
  // The peek key itself goes on to the converter too (a modifier alone has
  // no binding).
  if (key == Key::kPeek) {
    if (!release && context.peek_available && !peeking_) {
      peeking_ = true;
      effects.redraw = true;
    } else if (release && peeking_) {
      peeking_ = false;
      effects.redraw = true;
    }
    return;
  }
  if (!peeking_ || release) {
    return;
  }
  peeking_ = false;
  if (key == Key::kEnter) {
    effects.commit_peek = true;
    effects.consumed = true;
    return;
  }
  // Any other key: the peek key is just a modifier now.
  effects.redraw = true;
}

HoldKeys::Effects HoldKeys::OnTimer(Timer timer, const Context& context) {
  Effects effects;
  if (timer == Timer::kVoice) {
    if (voice_ == Voice::kPressed) {
      voice_ = Voice::kTalking;
      effects.redraw = true;
    }
  } else if (completion_ == Completion::kPressed &&
             context.completion_available) {
    completion_ = Completion::kAccepted;
    effects.accept_completion = true;
  }
  return effects;
}

void HoldKeys::OnRecognized() {
  if (voice_ == Voice::kRecognizing) {
    voice_ = Voice::kIdle;
  }
  // The kept events go again now, as if they came now.
  kept_down_.clear();
}

bool HoldKeys::Waits(uint32_t id, bool release) const {
  if (!release) return recognizing();
  // A release goes with its press: kept, or already gone as usual.
  return std::find(kept_down_.begin(), kept_down_.end(), id) !=
         kept_down_.end();
}

void HoldKeys::Keep(uint32_t id, bool release) {
  if (!release) kept_down_.push_back(id);
}

HoldKeys::Effects HoldKeys::CancelVoice() {
  Effects effects;
  effects.stop_timers.push_back(Timer::kVoice);
  kept_down_.clear();  // the kept events are dropped with the recording
  if (voice_ != Voice::kIdle) {
    effects.cancel_voice = true;
    effects.redraw = listening();
    voice_ = Voice::kIdle;
  }
  return effects;
}

HoldKeys::Effects HoldKeys::CancelCompletion() {
  Effects effects;
  effects.stop_timers.push_back(Timer::kCompletion);
  completion_ = Completion::kIdle;
  return effects;
}

}  // namespace zen
}  // namespace mozc
