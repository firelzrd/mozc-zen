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


#ifndef MOZC_VOICE_VOICE_INPUT_H_
#define MOZC_VOICE_VOICE_INPUT_H_

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mozc::voice {

// Push-to-talk speech recognition: records from the default microphone
// (PulseAudio) between Start() and Finish(), then recognizes the recording
// with ReazonSpeech k2 (sherpa-onnx) in the background. With a VAD the
// recording is cut in pauses; finished pieces are recognized while recording
// goes on, and partial results recognize only the piece being spoken.
//
// Thread-safe for one caller thread (the input method's event loop); the
// callbacks run on internal threads.
class VoiceInput {
 public:
  struct Options {
    // Directory with encoder/decoder/joiner-epoch-99-avg-1.int8.onnx and
    // tokens.txt.
    std::string model_dir;
    int num_threads = 2;
    // Recordings whose loudest 20 ms frame is quieter than this (RMS, full
    // scale 1.0) are taken as silence: the recognizer makes words up from
    // noise. 0.016 is about -36 dBFS.
    float min_peak_rms = 0.016f;
    // Silero VAD model (silero_vad.onnx): recordings are cut in pauses and
    // each piece is recognized once. Empty: recognized whole.
    std::string vad_model;
    // For tests: 16 kHz samples played as the microphone (real-time pace).
    std::vector<float> fake_microphone;
  };

  // Returns nullptr if Mozc was built without sherpa-onnx or the model files
  // are missing. The model is loaded in the background.
  static std::unique_ptr<VoiceInput> Create(const Options& options);

  // A recognition not yet done gets an empty text (its callback is called
  // once in every case).
  virtual ~VoiceInput() = default;

  // Starts recording; false if already recording.
  virtual bool Start() = 0;
  // Options::min_peak_rms from now on (the user's setting, applied without
  // reloading the model).
  virtual void SetMinPeakRms(float min_peak_rms) = 0;
  // Stops recording and recognizes it; `done` gets the text (empty if
  // nothing was recognized or the recording failed).
  virtual void Finish(std::function<void(std::string)> done) = 0;
  // Stops recording and drops it.
  virtual void Cancel() = 0;
  virtual bool recording() const = 0;
  // Waits until the model has been loaded (or failed to load).
  virtual void WaitUntilLoaded() = 0;
  // Nothing recorded or recognized, nor waiting to be: the instance can be
  // replaced without losing anything (a new model for new settings).
  virtual bool idle() const = 0;
  // Recognizes 16 kHz mono samples in the background (as Finish() does with
  // a recording); for tools and tests.
  virtual void Recognize(std::vector<float> samples,
                         std::function<void(std::string)> done) = 0;
  // While recording, recognizes what has been recorded so far every
  // `interval_ms` and gives it to `partial` (empty function: none).
  virtual void SetPartialCallback(std::function<void(std::string)> partial,
                                  int interval_ms) = 0;
};

}  // namespace mozc::voice

#endif  // MOZC_VOICE_VOICE_INPUT_H_
