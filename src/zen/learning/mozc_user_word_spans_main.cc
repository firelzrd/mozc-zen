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

// Where Mozc's own conversion uses a user dictionary word, for evaluation
// (experiments/zenz/bench/learned_bias/dicteval.py): with the words of
// WORDS (dict_words.tsv: id, kind, reading, surface, category, ...) as the
// user dictionary, converts each case of CASES (id, left, reading) with
// Mozc's converter (OSS data set) and prints, per case, the user words
// that are the content of a segment of its conversion, as
// ZenzSupplementalModel::UserWordSpans takes them (content key of 2
// characters or more, other than the content value):
//
//   mozc_user_word_spans_main WORDS CASES > spans.tsv
//   rows: case id, reading position (characters), content key, value
//
// The left context is not used. Runs in a temporary profile.

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/statusor.h"
#include "base/file/temp_dir.h"
#include "base/system_util.h"
#include "base/util.h"
#include "composer/composer.h"
#include "converter/segments.h"
#include "data_manager/oss/oss_data_manager.h"
#include "engine/engine.h"
#include "engine/modules.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "request/conversion_request.h"

namespace {

std::vector<std::string> Split(const std::string& line) {
  std::vector<std::string> out;
  std::istringstream ss(line);
  std::string f;
  while (std::getline(ss, f, '\t')) out.push_back(f);
  if (!line.empty() && line.back() == '\t') out.push_back("");
  return out;
}

mozc::user_dictionary::UserDictionary::PosType PosOf(
    const std::string& category) {
  using U = mozc::user_dictionary::UserDictionary;
  if (category == "given") return U::FIRST_NAME;
  if (category == "family") return U::FAMILY_NAME;
  if (category == "place") return U::PLACE_NAME;
  if (category == "company") return U::ORGANIZATION_NAME;
  return U::NOUN;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: %s WORDS CASES\n", argv[0]);
    return 2;
  }
  absl::StatusOr<mozc::TempDirectory> profile =
      mozc::TempDirectory::Default().CreateTempDirectory();
  if (!profile.ok()) return 1;
  mozc::SystemUtil::SetUserProfileDirectory(profile->path());

  mozc::user_dictionary::UserDictionaryStorage storage;
  mozc::user_dictionary::UserDictionary* dictionary =
      storage.add_dictionaries();
  absl::flat_hash_set<std::string> words;  // reading \t surface
  {
    std::ifstream f(argv[1]);
    std::string line;
    while (std::getline(f, line)) {
      if (line.empty() || line[0] == '#') continue;
      const std::vector<std::string> c = Split(line);
      if (c.size() < 5) continue;
      auto* entry = dictionary->add_entries();
      entry->set_key(c[2]);
      entry->set_value(c[3]);
      entry->set_pos(PosOf(c[4]));
      words.insert(c[2] + "\t" + c[3]);
    }
  }
  auto modules = mozc::engine::Modules::Create(
      std::make_unique<mozc::oss::OssDataManager>());
  if (!modules.ok()) return 1;
  (*modules)->GetUserDictionary().WaitForReloader();
  (*modules)->GetUserDictionary().Load(storage);
  auto engine = mozc::Engine::CreateEngine(*std::move(modules));
  if (!engine.ok()) return 1;
  std::shared_ptr<const mozc::ConverterInterface> converter =
      (*engine)->GetConverter();

  std::ifstream f(argv[2]);
  std::string line;
  while (std::getline(f, line)) {
    const std::vector<std::string> c = Split(line);
    if (c.size() < 3 || c[2].empty()) continue;
    mozc::composer::Composer composer;
    composer.SetPreeditTextForTestOnly(c[2]);
    const mozc::ConversionRequest request =
        mozc::ConversionRequestBuilder()
            .SetComposer(composer)
            .SetRequestType(mozc::ConversionRequest::CONVERSION)
            .Build();
    mozc::Segments segments;
    if (!converter->StartConversion(request, &segments)) continue;
    size_t pos = 0;
    for (const mozc::Segment& segment : segments.conversion_segments()) {
      if (segment.candidates_size() > 0) {
        const mozc::converter::Candidate& top = segment.candidate(0);
        // With $SPANS_SEGMENTS: every segment, as "seg" rows on stderr.
        if (std::getenv("SPANS_SEGMENTS") != nullptr) {
          std::fprintf(stderr, "seg\t%s\t%zu\t%s\t%s\n", c[0].c_str(), pos,
                       top.content_key.c_str(), top.content_value.c_str());
        }
        if (mozc::Util::CharsLen(top.content_key) >= 2 &&
            top.content_key != top.content_value &&
            words.contains(top.content_key + "\t" + top.content_value)) {
          std::printf("%s\t%zu\t%s\t%s\n", c[0].c_str(), pos,
                      top.content_key.c_str(), top.content_value.c_str());
        }
      }
      pos += mozc::Util::CharsLen(segment.key());
    }
  }
  return 0;
}
