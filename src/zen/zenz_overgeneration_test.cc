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


// The model sometimes writes past the reading (きしゅ -> 機種機, こうこう ->
// 高校高校). With a real model ($MOZC_ZENZ_TEST_MODEL) and Mozc's real data
// (its reverse conversion), none of those reaches the display (the greedy
// result) or the candidates (the beam).

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "dictionary/dictionary_interface.h"
#include "data_manager/oss/oss_data_manager.h"
#include "engine/engine.h"
#include "engine/modules.h"
#include "prediction/result.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "testing/gunit.h"
#include "zenz/dictionary_reading.h"
#include "zenz/zenz_supplemental_model.h"

namespace mozc::zen {
namespace {

constexpr const char* kBad[] = {"機種機", "高校高校", "学校学校", "高校生高校生",
                                "高校高校高校"};

struct Shown {
  std::string greedy;  // the live display's (what the keystroke shows)
  std::string beam_top;
  std::vector<std::string> beam;
};

prediction::Result BaseOf(const std::string& key) {
  prediction::Result base;
  base.key = key;
  base.value = key;
  return base;
}

Shown Decode(zenz::ZenzSupplementalModel& zenz, const std::string& key,
          const commands::Request& request) {
  Shown shown;
  const ConversionRequest suggestion =
      ConversionRequestBuilder()
          .SetConfig(config::Config())
          .SetRequest(request)
          .SetRequestType(ConversionRequest::SUGGESTION)
          .SetKey(key)
          .Build();
  // (No result: the display stays Mozc's, as for a failed alignment.)
  for (int i = 0; i < 40; ++i) {
    const std::optional<prediction::Result> r =
        zenz.LiveDisplay(suggestion, BaseOf(key), /*start=*/true);
    if (r.has_value()) {
      shown.greedy = r->value;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  const ConversionRequest conversion =
      ConversionRequestBuilder()
          .SetConfig(config::Config())
          .SetRequest(request)
          .SetRequestType(ConversionRequest::CONVERSION)
          .SetKey(key)
          .Build();
  std::vector<prediction::Result> results = {BaseOf(key)};
  zenz.PostCorrect(conversion, results);
  for (const prediction::Result& r : results) shown.beam.push_back(r.value);
  if (!shown.beam.empty()) shown.beam_top = shown.beam.front();
  return shown;
}

TEST(ZenzOvergenerationTest, NeverShown) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  engine::ModulesPresetBuilder builder;
  auto modules = builder.Build(std::make_unique<oss::OssDataManager>());
  ASSERT_TRUE(modules.ok());
  const dictionary::DictionaryInterface* dictionary =
      &(*modules)->GetDictionary();
  const dictionary::UserDictionaryInterface* user_dictionary =
      &(*modules)->GetUserDictionary();
  auto engine = Engine::CreateEngine(std::move(modules.value()));
  ASSERT_TRUE(engine.ok());

  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  zenz::ZenzModel::Options model_options;
  model_options.n_threads = 4;
  auto zenz = zenz::ZenzSupplementalModel::CreateFromFile(
      path, model_options, zenz::ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  zenz->SetUpdateCallback([] {});

  // What one check costs (the first one loads pages of the dictionary).
  for (const auto& [text, key] :
       std::vector<std::pair<std::string, std::string>>{
           {"機種機", "きしゅ"},
           {"高校高校", "こうこう"},
           {"高校生高校生", "こうこうせい"},
           {"機種", "きしゅ"},
           {"手間", "てま"}}) {
    constexpr int kRuns = 200;
    bool reads = false;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kRuns; ++i) {
      reads = zenz::DictionaryReads(*dictionary, text, key);
    }
    std::cout << "check " << text << " / " << key << " -> " << reads << " "
              << std::chrono::duration_cast<std::chrono::microseconds>(
                     std::chrono::steady_clock::now() - t0)
                         .count() /
                     double(kRuns)
              << " us" << std::endl;
  }
  const std::vector<std::string> keys = {"きしゅ", "こうこう", "きしゃ",
                                         "こうこうせい", "がっこう",
                                         "きしゅをかえる"};
  for (const bool guarded : {false, true}) {
    if (guarded) {
      zenz->SetDictionaries(user_dictionary, dictionary);
      zenz->ClearCache();
    }
    for (const std::string& key : keys) {
      const auto start = std::chrono::steady_clock::now();
      const Shown shown = Decode(*zenz, key, request);
      const auto ms = std::chrono::duration_cast<std::chrono::microseconds>(
                          std::chrono::steady_clock::now() - start)
                          .count() /
                      1000.0;
      std::cout << (guarded ? "after  " : "before ") << key
                << " greedy=" << shown.greedy << " beam_top=" << shown.beam_top
                << " beam=";
      for (const std::string& b : shown.beam) std::cout << b << ",";
      std::cout << " (" << ms << " ms)\n";
      if (!guarded) continue;
      for (const char* bad : kBad) {
        EXPECT_NE(shown.greedy, bad) << key;
        for (const std::string& b : shown.beam) EXPECT_NE(b, bad) << key;
      }
    }
  }
}

}  // namespace
}  // namespace mozc::zen
