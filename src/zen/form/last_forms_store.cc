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

#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>

#include "absl/synchronization/mutex.h"
#include "zen/form/form_layer.h"

namespace mozc::zen::form {

LastFormsStore& LastFormsStore::Global() {
  static LastFormsStore* store = new LastFormsStore;
  return *store;
}

LastForms LastFormsStore::Get() const {
  absl::MutexLock lock(mutex_);
  return last_;
}

void LastFormsStore::Choose(FormGroup group, Width width) {
  if (group == FormGroup::kNone) return;
  absl::MutexLock lock(mutex_);
  Wins& wins = wins_[static_cast<size_t>(group)];
  (width == Width::kFull ? wins.full : wins.half) += 1;
  if (wins.full > wins.half) last_.Set(group, Width::kFull);
  if (wins.half > wins.full) last_.Set(group, Width::kHalf);
}

void LastFormsStore::Clear() {
  absl::MutexLock lock(mutex_);
  wins_ = {};
  last_ = LastForms();
}

bool LastFormsStore::Save(const std::string& path) const {
  absl::MutexLock lock(mutex_);
  std::ofstream out(path, std::ios::trunc);
  for (size_t i = 0; i < wins_.size(); ++i) {
    if (wins_[i].half == 0 && wins_[i].full == 0) continue;
    out << i << ' ' << wins_[i].half << ' ' << wins_[i].full << '\n';
  }
  return out.good();
}

void LastFormsStore::Load(const std::string& path) {
  Clear();
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream fields(line);
    size_t group = 0;
    uint32_t half = 0, full = 0;
    if (!(fields >> group >> half >> full) || group == 0 ||
        group >= wins_.size()) {
      continue;
    }
    for (uint32_t i = 0; i < half; ++i) {
      Choose(static_cast<FormGroup>(group), Width::kHalf);
    }
    for (uint32_t i = 0; i < full; ++i) {
      Choose(static_cast<FormGroup>(group), Width::kFull);
    }
  }
}

}  // namespace mozc::zen::form
