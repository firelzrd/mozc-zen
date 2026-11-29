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

#ifndef MOZC_ZEN_ZEN_COMPLETIONS_H_
#define MOZC_ZEN_ZEN_COMPLETIONS_H_

// Completions for the server's clients (the Windows TIP): how the
// composition may go on, asked of zenz after each output and added to a
// later one (the client asks again, Output.refresh_after_ms) as the
// preedit's COMPLETION segment and Output.zen_completion. The fcitx5 addon,
// which runs the engine itself, asks zenz on its own instead.

#include <memory>

#include "protocol/commands.pb.h"
#include "zenz/zenz_supplemental_model.h"

namespace mozc {
namespace zen {

class ZenCompletions {
 public:
  explicit ZenCompletions(zenz::ZenzSupplementalModel* zenz);
  ~ZenCompletions();

  // After a key's or command's output (`overlay`: the voice overlay or the
  // peek is shown, so no completion).
  void OnOutput(commands::Command* command, bool overlay);

 private:
  struct Shared;
  zenz::ZenzSupplementalModel* zenz_;
  // Also held by the answers on their way (zenz's worker thread).
  std::shared_ptr<Shared> shared_;
};

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ZEN_COMPLETIONS_H_
