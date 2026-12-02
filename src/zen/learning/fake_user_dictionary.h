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

#ifndef MOZC_ZEN_LEARNING_FAKE_USER_DICTIONARY_H_
#define MOZC_ZEN_LEARNING_FAKE_USER_DICTIONARY_H_

// A user dictionary of words set by a test (GetWords, LookupExact,
// suppression); thread-safe.

#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "protocol/user_dictionary_storage.pb.h"

namespace mozc::zen {

class FakeUserDictionary : public dictionary::UserDictionaryInterface {
 public:
  // A word of the POS `id`.
  static dictionary::Token Word(absl::string_view key, absl::string_view value,
                                uint16_t id) {
    return dictionary::Token(key, value, 0, id, id,
                             dictionary::Token::USER_DICTIONARY);
  }

  void SetWords(std::vector<dictionary::Token> words) {
    std::lock_guard<std::mutex> lock(mutex_);
    words_ = std::move(words);
  }
  void Suppress(std::string key, std::string value) {
    std::lock_guard<std::mutex> lock(mutex_);
    suppressed_.emplace(std::move(key), std::move(value));
  }

  std::vector<dictionary::Token> GetWords() const override {
    std::lock_guard<std::mutex> lock(mutex_);
    return words_;
  }
  void LookupExact(absl::string_view key, Callback* callback) const override {
    for (dictionary::Token& word : GetWords()) {
      if (word.key == key) callback->OnToken(key, key, std::move(word));
    }
  }
  bool IsSuppressedEntry(absl::string_view key,
                         absl::string_view value) const override {
    std::lock_guard<std::mutex> lock(mutex_);
    return suppressed_.contains({std::string(key), std::string(value)});
  }
  bool HasSuppressedEntries() const override {
    std::lock_guard<std::mutex> lock(mutex_);
    return !suppressed_.empty();
  }
  void WaitForReloader() override {}
  std::vector<std::string> GetPosList() const override { return {}; }
  bool Load(const user_dictionary::UserDictionaryStorage&) override {
    return true;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<dictionary::Token> words_;
  std::set<std::pair<std::string, std::string>> suppressed_;
};

}  // namespace mozc::zen

#endif  // MOZC_ZEN_LEARNING_FAKE_USER_DICTIONARY_H_
