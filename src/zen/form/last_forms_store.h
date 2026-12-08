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

#ifndef MOZC_ZEN_FORM_LAST_FORMS_STORE_H_
#define MOZC_ZEN_FORM_LAST_FORMS_STORE_H_

#include <array>
#include <cstdint>
#include <string>

#include "absl/base/thread_annotations.h"
#include "absl/synchronization/mutex.h"
#include "zen/form/form_layer.h"

namespace mozc::zen::form {

// The "last form" of each group (the settings' 学習 / LAST_FORM), kept by
// the layer: updated only by the user's explicit choice of a width (F8-F10 on
// a text, or another width from the list), never by a plain commit. Zen's
// evidence rule: a width wins with each choice; the last form is the width
// with more wins than the other (a tie keeps what it was). Not a copy of
// Mozc's character form history (which the model's learning replaces).
class LastFormsStore {
 public:
  // The process's store (what the exit and the Space list read).
  static LastFormsStore& Global();

  LastForms Get() const;
  // The user chose `width` for a character of `group`.
  void Choose(FormGroup group, Width width);

  // A text file; Save writes it whole. Load of a missing or broken file
  // leaves the defaults.
  void Load(const std::string& path);
  bool Save(const std::string& path) const;
  // Back to the defaults (Engine::ClearUserHistory).
  void Clear();

 private:
  struct Wins {
    uint32_t half = 0;
    uint32_t full = 0;
  };
  mutable absl::Mutex mutex_;
  std::array<Wins, 15> wins_ ABSL_GUARDED_BY(mutex_){};
  LastForms last_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace mozc::zen::form

#endif  // MOZC_ZEN_FORM_LAST_FORMS_STORE_H_
