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

#include "zenz/dictionary_reading.h"

#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"

namespace mozc::zenz {
namespace {

constexpr int kMaxLookups = 64;

// The words at the start of `value` among those whose keys are prefixes of
// `key`: (bytes of the value, bytes of the key).
class Words : public dictionary::DictionaryInterface::Callback {
 public:
  explicit Words(absl::string_view value) : value_(value) {}
  ResultType OnToken(absl::string_view, absl::string_view,
                     dictionary::Token token) override {
    if (!token.value.empty() && !token.key.empty() &&
        absl::StartsWith(value_, token.value)) {
      found_.emplace(token.value.size(), token.key.size());
    }
    return TRAVERSE_CONTINUE;
  }
  const std::set<std::pair<size_t, size_t>>& found() const { return found_; }

 private:
  const absl::string_view value_;
  std::set<std::pair<size_t, size_t>> found_;
};

class Search {
 public:
  Search(const dictionary::DictionaryInterface& dictionary,
         absl::string_view value, absl::string_view key)
      : dictionary_(dictionary), value_(value), key_(key) {}

  // Whether value_ from `v` reads as key_ from `k`; false for the paths
  // already tried.
  bool Reads(size_t v, size_t k) {
    if (v == value_.size() || k == key_.size()) {
      return v == value_.size() && k == key_.size();
    }
    if (!tried_.emplace(v, k).second) return false;
    if (++lookups_ > kMaxLookups) {
      cut_ = true;
      return false;
    }
    Words words(value_.substr(v));
    dictionary_.LookupPrefix(key_.substr(k), &words);
    for (const auto& [value_bytes, key_bytes] : words.found()) {
      if (Reads(v + value_bytes, k + key_bytes)) return true;
    }
    return false;
  }
  bool cut() const { return cut_; }

 private:
  const dictionary::DictionaryInterface& dictionary_;
  const absl::string_view value_;
  const absl::string_view key_;
  std::set<std::pair<size_t, size_t>> tried_;
  int lookups_ = 0;
  bool cut_ = false;
};

}  // namespace

bool DictionaryReads(const dictionary::DictionaryInterface& dictionary,
                     const absl::string_view value,
                     const absl::string_view key) {
  Search search(dictionary, value, key);
  return search.Reads(0, 0) || search.cut();
}

}  // namespace mozc::zenz
