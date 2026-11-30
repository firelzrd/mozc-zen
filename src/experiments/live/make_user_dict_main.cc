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


// Writes a user dictionary for experiments: each argument "reading:word"
// becomes a noun entry of <profile>/user_dictionary.db.
//   make_user_dict_main --profile=DIR きょうこう:京工 ...
// "reading:word:suppress" makes a suppression word (抑制単語).

#include <iostream>
#include <string>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "base/file_util.h"
#include "client/user_dictionary/user_dictionary_storage.h"
#include "protocol/user_dictionary_storage.pb.h"

ABSL_FLAG(std::string, profile, "", "user profile directory");

int main(int argc, char** argv) {
  const std::vector<char*> args = absl::ParseCommandLine(argc, argv);
  mozc::UserDictionaryStorage storage(mozc::FileUtil::JoinPath(
      absl::GetFlag(FLAGS_profile), "user_dictionary.db"));
  mozc::user_dictionary::UserDictionary* dictionary =
      storage.GetProto().add_dictionaries();
  dictionary->set_id(1);
  dictionary->set_name("experiment");
  for (size_t i = 1; i < args.size(); ++i) {
    const std::string arg = args[i];
    const size_t colon = arg.find(':');
    auto* entry = dictionary->add_entries();
    // "reading:word" (a noun) or "reading:word:suppress" (抑制単語).
    std::string value = arg.substr(colon + 1);
    auto pos = mozc::user_dictionary::UserDictionary::NOUN;
    if (constexpr absl::string_view kSuppress = ":suppress";
        absl::EndsWith(value, kSuppress)) {
      value.resize(value.size() - kSuppress.size());
      pos = mozc::user_dictionary::UserDictionary::SUPPRESSION_WORD;
    }
    entry->set_key(arg.substr(0, colon));
    entry->set_value(value);
    entry->set_pos(pos);
  }
  if (!storage.Lock() || !storage.Save().ok()) {
    std::cerr << "cannot save\n";
    return 1;
  }
  storage.UnLock();
  return 0;
}
