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

// Prints the learned bias entries the engine builds from the user
// dictionary of a profile (UserDictionaryEntries, with the OSS data set),
// in learned_bias_eval's ENTRIES format (scope "*"), for evaluation:
//
//   user_dictionary_entries_main PROFILE_DIR > entries.tsv
//
// PROFILE_DIR holds user_dictionary.db (and disabled_user_dictionaries);
// use a copy: the engine's modules may write files there.

#include <cstdio>
#include <memory>
#include <string>

#include "absl/status/statusor.h"
#include "base/system_util.h"
#include "data_manager/oss/oss_data_manager.h"
#include "engine/modules.h"
#include "zen/learning/bias_builder.h"
#include "zenz/learned_bias.h"

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s PROFILE_DIR\n", argv[0]);
    return 2;
  }
  mozc::SystemUtil::SetUserProfileDirectory(argv[1]);
  absl::StatusOr<std::unique_ptr<mozc::engine::Modules>> modules =
      mozc::engine::Modules::Create(
          std::make_unique<mozc::oss::OssDataManager>());
  if (!modules.ok()) {
    std::fprintf(stderr, "no modules\n");
    return 1;
  }
  auto& user_dictionary = (*modules)->GetUserDictionary();
  user_dictionary.Reload();
  user_dictionary.WaitForReloader();
  for (const mozc::zenz::LearnedEntry& e : mozc::zen::UserDictionaryEntries(
           user_dictionary, (*modules)->GetPosMatcher())) {
    std::printf("*\t%s\t\t%s\t%s\t0\n", e.reading.c_str(), e.surface.c_str(),
                e.kind == mozc::zenz::LearnedKind::kName ? "name" : "dict");
  }
  return 0;
}
