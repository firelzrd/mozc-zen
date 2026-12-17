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


#ifndef MOZC_LIVE_LIVE_DRIVER_H_
#define MOZC_LIVE_LIVE_DRIVER_H_

// The live editor's driver: runs the conversions the editor asks for
// (live_editor.h) with a ConversionProvider, and decides when.
//
// Candidates are got at once (the editor waits for them), and so is a quick
// conversion of a block to be converted by itself. A display is
// asked for at once, and given to the editor when the provider has it
// (now, or after a background update). While a key repeats and a display
// is on its way, a newer one is not asked for: the latest waits and is
// asked for when the one on its way comes (the cut moves at a key's repeat
// rate faster than conversions come). Displays asked for before the latest
// that are ready by then go to the editor too (it fills interim blocks from
// them).

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "live/live_editor.h"

namespace mozc {
namespace live {

// Conversions for the driver. Implementations wrap the supplemental model
// (zenz) and Mozc's converter.
class ConversionProvider {
 public:
  virtual ~ConversionProvider() = default;
  // The display of `reading` after `left` (parts the model is unsure of in
  // kana), `fixed` shown as they are, if ready; else nullopt, and it is
  // decoded in the background (a background update follows).
  virtual std::optional<std::vector<Span>> Display(
      const std::string& left, const std::string& reading,
      const std::vector<FixedSpan>& fixed) = 0;
  // The display if decoded by now; nothing is started.
  virtual std::optional<std::vector<Span>> Peek(
      const std::string& left, const std::string& reading,
      const std::vector<FixedSpan>& fixed) = 0;
  // A conversion of one block to show while its display is decoded: at once,
  // without the model.
  virtual std::string Quick(const std::string& left,
                            const std::string& reading) = 0;
  // The candidates for one block, best first (may wait); with
  // `words_first`, the user dictionary's words of the reading before the
  // others.
  virtual std::vector<std::string> Candidates(const std::string& left,
                                              const std::string& reading,
                                              bool words_first) = 0;
};

class LiveDriver {
 public:
  LiveDriver(LiveEditor* editor, ConversionProvider* provider)
      : editor_(editor), provider_(provider) {}

  // After an event: runs what the editor asked for. `repeating`: the event
  // came from a key repeating.
  void Run(bool repeating);
  // A background conversion finished (the provider's notice): what is ready
  // goes to the editor, and the display waiting is asked for. True if what
  // is shown changed.
  bool OnBackgroundUpdate();
  // Nothing asked for any more (the editor ended).
  void Reset();

 private:
  // Asks the provider for a display; gives it to the editor if ready.
  void Ask(Request request);

  LiveEditor* editor_;
  ConversionProvider* provider_;
  // Displays asked for and not come yet, oldest first.
  std::vector<Request> asked_;
  // The latest display not asked for yet (a key repeating).
  std::optional<Request> waiting_;
};

}  // namespace live
}  // namespace mozc

#endif  // MOZC_LIVE_LIVE_DRIVER_H_
