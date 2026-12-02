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

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "testing/gunit.h"
#include "zen/engine_settings.h"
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

TEST_F(ZenzSwitcherTest, ClosedReleasesTheNpuAndReopensWithANewModel) {
  auto switcher = MakeSwitcher();
  switcher->Want(Settings(1, /*npu=*/true, /*gpu=*/false));
  WaitForInstalls(*switcher, 1);
  // Switched off: no model, and the closed one lets go of the NPU then.
  switcher->Want(std::nullopt);
  WaitForInstalls(*switcher, 2);
  EXPECT_FALSE(switcher->IsAvailable());
  EXPECT_EQ(events_.Get(),
            (std::vector<std::string>{"build 1", "release 1"}));
  // On again: built anew (nothing in use to hand the NPU over).
  switcher->Want(Settings(1, /*npu=*/true, /*gpu=*/false));
  WaitForInstalls(*switcher, 3);
  switcher.reset();
  EXPECT_EQ(events_.Get(), (std::vector<std::string>{"build 1", "release 1",
                                                     "build 1"}));
}

}  // namespace
}  // namespace mozc::zen
