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

#include "zen/zenz_switcher.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "composer/composer.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/pos_matcher.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "testing/gunit.h"
#include "zen/engine_settings.h"
#include "zen/file_change_check.h"
#include "zen/learning/classifier.h"
#include "zen/learning/fake_user_dictionary.h"
#include "zen/learning/learned_store.h"
#include "zen/learning/zen_learning.h"
#include "zenz/learned_bias.h"
#include "zenz/zenz_supplemental_model.h"

namespace mozc::zen {
namespace {

using Model = ZenzSwitcher::Model;

// What happened, in order: "build <threads>", "release <threads>" (the model
// built for those settings released its NPU).
class Events {
 public:
  void Add(std::string event) {
    std::lock_guard<std::mutex> lock(mutex_);
    events_.push_back(std::move(event));
  }
  std::vector<std::string> Get() {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_;
  }

 private:
  std::mutex mutex_;
  std::vector<std::string> events_;
};

class ZenzSwitcherTest : public ::testing::Test {
 protected:
  std::unique_ptr<ZenzSwitcher> MakeSwitcher() {
    return std::make_unique<ZenzSwitcher>(
        [this](const ZenzEngineSettings& settings) {
          events_.Add("build " + std::to_string(settings.threads));
          // A model without llama.cpp: only its identity matters here.
          auto model = std::make_unique<Model>(nullptr, Model::Options());
          std::lock_guard<std::mutex> lock(mutex_);
          threads_of_[model.get()] = settings.threads;
          return model;
        },
        [this](Model& model) {
          int threads;
          {
            std::lock_guard<std::mutex> lock(mutex_);
            threads = threads_of_[&model];
          }
          events_.Add("release " + std::to_string(threads));
        });
  }

  static ZenzEngineSettings Settings(int threads, bool npu, bool gpu) {
    ZenzEngineSettings settings;
    settings.model_path = "/models/zenz.gguf";
    settings.threads = threads;
    settings.npu = npu;
    settings.gpu = gpu;
    return settings;
  }

  // Waits until `switcher` has put `n` models (or none) in use.
  static void WaitForInstalls(const ZenzSwitcher& switcher, uint64_t n) {
    for (int i = 0; i < 1000 && switcher.installs() < n; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_EQ(switcher.installs(), n);
  }

  Events events_;
  std::mutex mutex_;
  std::map<const Model*, int> threads_of_;
};

TEST_F(ZenzSwitcherTest, TheModelInUseReleasesTheNpuBeforeTheNextIsBuilt) {
  auto switcher = MakeSwitcher();
  switcher->Want(Settings(1, /*npu=*/true, /*gpu=*/false));
  WaitForInstalls(*switcher, 1);
  switcher->Want(Settings(2, /*npu=*/true, /*gpu=*/false));
  WaitForInstalls(*switcher, 2);
  switcher.reset();
  // Nothing in use at first; then model 1 lets go before model 2 opens it.
  EXPECT_EQ(events_.Get(),
            (std::vector<std::string>{"build 1", "release 1", "build 2"}));
}

TEST_F(ZenzSwitcherTest, NoHandOverWhenTheNextModelDoesNotUseTheNpu) {
  auto switcher = MakeSwitcher();
  switcher->Want(Settings(1, /*npu=*/true, /*gpu=*/false));
  WaitForInstalls(*switcher, 1);
  // On the GPU (which goes before the NPU), or on the CPU: the model in use
  // keeps its NPU until it is retired.
  switcher->Want(Settings(2, /*npu=*/true, /*gpu=*/true));
  WaitForInstalls(*switcher, 2);
  switcher->Want(Settings(3, /*npu=*/false, /*gpu=*/false));
  WaitForInstalls(*switcher, 3);
  switcher.reset();
  EXPECT_EQ(events_.Get(),
            (std::vector<std::string>{"build 1", "build 2", "build 3"}));
}

std::shared_ptr<const zenz::LearnedBias> Bias(std::string reading,
                                              std::string surface) {
  zenz::LearnedEntry e;
  e.reading = std::move(reading);
  e.surface = std::move(surface);
  e.kind = zenz::LearnedKind::kDictionary;
  return std::make_shared<const zenz::LearnedBias>(
      std::vector<zenz::LearnedEntry>{e});
}

TEST_F(ZenzSwitcherTest, TheLearnedBiasGoesToEveryModel) {
  std::mutex mutex;
  std::vector<Model*> built;
  ZenzSwitcher switcher([&](const ZenzEngineSettings&) {
    auto model = std::make_unique<Model>(nullptr, Model::Options());
    std::lock_guard<std::mutex> lock(mutex);
    built.push_back(model.get());
    return model;
  });
  auto last = [&] {
    std::lock_guard<std::mutex> lock(mutex);
    return built.back();
  };
  // Set before any model: the first one gets it.
  const auto first = Bias("はし", "橋");
  switcher.SetLearnedBias(first);
  switcher.Want(Settings(1, /*npu=*/false, /*gpu=*/false));
  WaitForInstalls(switcher, 1);
  EXPECT_EQ(last()->learned_bias(), first);
  // A new one: to the model in use.
  const auto second = Bias("はし", "箸");
  switcher.SetLearnedBias(second);
  EXPECT_EQ(last()->learned_bias(), second);
  // And to the next model.
  switcher.Want(Settings(2, /*npu=*/false, /*gpu=*/false));
  WaitForInstalls(switcher, 2);
  EXPECT_EQ(last()->learned_bias(), second);
  switcher.SetLearnedBias(nullptr);
  EXPECT_EQ(last()->learned_bias(), nullptr);
}

// The engine's hooks (SupplementalModelInterface) go to the learning, whose
// tables go to the model in use.
TEST_F(ZenzSwitcherTest, TheHooksGoToTheLearning) {
  const testing::MockDataManager data_manager;
  const dictionary::PosMatcher pos_matcher(data_manager.GetPosMatcherData());
  FakeUserDictionary user_dictionary;
  std::atomic<uint64_t> stamp = 1;
  std::mutex mutex;
  Model* model = nullptr;
  ZenzSwitcher switcher([&](const ZenzEngineSettings&) {
    auto built = std::make_unique<Model>(nullptr, Model::Options());
    std::lock_guard<std::mutex> lock(mutex);
    model = built.get();
    return built;
  });
  switcher.Want(Settings(1, /*npu=*/false, /*gpu=*/false));
  WaitForInstalls(switcher, 1);
  // Without a learning: nothing.
  switcher.ClearUserHistory();
  switcher.ClearHistoryEntry("きかい", "機械");
  switcher.UserDictionaryReloading();

  ZenLearning::Options options;
  options.dictionary_stamp = [&stamp]() -> FileChangeCheck::Stamp {
    return stamp.load();
  };
  switcher.SetLearning(std::make_unique<ZenLearning>(
      user_dictionary, user_dictionary, pos_matcher, KanjiVariants(),
      std::move(options),
      [&switcher](std::shared_ptr<const zenz::LearnedBias> bias) {
        switcher.SetLearnedBias(std::move(bias));
      }));
  ZenLearning& learning = *switcher.learning();

  const config::Config config;
  const commands::Request request;
  const composer::Composer composer;
  const ConversionRequest conversion = ConversionRequestBuilder()
                                           .SetConfig(config)
                                           .SetRequest(request)
                                           .SetComposer(composer)
                                           .Build();
  auto fix = [](const char* reading, const char* original,
                const char* chosen) {
    Correction c;
    c.reading = reading;
    c.original = original;
    c.chosen = chosen;
    return c;
  };
  ASSERT_TRUE(learning.Record(conversion, fix("きかい", "機会", "機械")));
  ASSERT_TRUE(learning.Record(conversion, fix("いし", "意思", "意志")));
  switcher.ClearHistoryEntry("きかい", "機械");
  ASSERT_EQ(learning.store().GetSnapshot().entries.size(), 1);
  EXPECT_EQ(learning.store().GetSnapshot().entries[0].surface, "意志");
  switcher.ClearUserHistory();
  EXPECT_TRUE(learning.store().GetSnapshot().entries.empty());

  // The user dictionary changed: a table with its word, in the model.
  const uint16_t noun = pos_matcher.GetGeneralNounId();
  user_dictionary.SetWords({FakeUserDictionary::Word("はし", "箸", noun)});
  stamp = 2;
  switcher.UserDictionaryReloading();
  bool got = false;
  for (int i = 0; i < 2000 && !got; ++i) {
    std::shared_ptr<const zenz::LearnedBias> bias;
    {
      std::lock_guard<std::mutex> lock(mutex);
      bias = model->learned_bias();
    }
    got = bias != nullptr && bias->entries().size() == 1 &&
          bias->entries()[0].surface == "箸";
    if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(got);
}

}  // namespace
}  // namespace mozc::zen
