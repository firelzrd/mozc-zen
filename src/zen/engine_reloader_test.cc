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

#include "zen/engine_reloader.h"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "testing/gunit.h"

namespace mozc::zen {
namespace {

using std::chrono::seconds;

// What the reloader did, as seen by a test; builds can be held back.
struct Log {
  std::mutex mutex;
  std::condition_variable changed;
  std::vector<int> built;      // settings, as builds start
  std::vector<int> installed;  // settings of the engines installed; -1: none
  std::vector<std::thread::id> destroyed_on;
  bool hold = false;     // builds wait while it is set
  bool fail = false;     // builds give nullptr

  template <typename Pred>
  bool WaitFor(Pred pred) {
    std::unique_lock<std::mutex> lock(mutex);
    return changed.wait_for(lock, seconds(10), pred);
  }
};

struct Engine {
  Engine(int settings, Log* log) : settings(settings), log(log) {}
  ~Engine() {
    std::lock_guard<std::mutex> lock(log->mutex);
    log->destroyed_on.push_back(std::this_thread::get_id());
    log->changed.notify_all();
  }
  const int settings;
  Log* const log;
};

using Reloader = EngineReloader<int, Engine>;

class EngineReloaderTest : public ::testing::Test {
 protected:
  std::unique_ptr<Reloader> MakeReloader() {
    return std::make_unique<Reloader>(
        [this](const int& settings) -> std::unique_ptr<Engine> {
          std::unique_lock<std::mutex> lock(log_.mutex);
          log_.built.push_back(settings);
          log_.changed.notify_all();
          log_.changed.wait(lock, [this] { return !log_.hold; });
          if (log_.fail) return nullptr;
          return std::make_unique<Engine>(settings, &log_);
        },
        [this](std::shared_ptr<Engine> engine) {
          std::shared_ptr<Engine> old;  // destroyed without the lock
          std::lock_guard<std::mutex> lock(log_.mutex);
          log_.installed.push_back(engine ? engine->settings : -1);
          old = std::exchange(current_, std::move(engine));
          log_.changed.notify_all();
        });
  }

  void Release() {
    std::lock_guard<std::mutex> lock(log_.mutex);
    log_.hold = false;
    log_.changed.notify_all();
  }

  Log log_;
  std::shared_ptr<Engine> current_;  // guarded by log_.mutex
};

TEST_F(EngineReloaderTest, BuildsAndInstallsTheWantedSettings) {
  auto reloader = MakeReloader();
  reloader->Want(1);
  ASSERT_TRUE(log_.WaitFor([&] { return log_.installed.size() == 1; }));
  EXPECT_EQ(log_.installed[0], 1);
  // The same settings again: nothing to do.
  reloader->Want(1);
  reloader->Want(2);
  ASSERT_TRUE(log_.WaitFor([&] { return log_.installed.size() == 2; }));
  EXPECT_EQ(log_.built, (std::vector<int>{1, 2}));
  EXPECT_EQ(log_.installed, (std::vector<int>{1, 2}));
}

TEST_F(EngineReloaderTest, CoalescesAndDropsStaleBuilds) {
  auto reloader = MakeReloader();
  log_.hold = true;
  reloader->Want(1);
  ASSERT_TRUE(log_.WaitFor([&] { return log_.built.size() == 1; }));
  // Changes while 1 builds: only the last is built after it.
  reloader->Want(2);
  reloader->Want(3);
  reloader->Want(4);
  Release();
  ASSERT_TRUE(log_.WaitFor([&] { return log_.installed.size() == 1; }));
  reloader.reset();  // waits for everything
  EXPECT_EQ(log_.built, (std::vector<int>{1, 4}));
  // 1 was stale when it was ready: thrown away (on the reloader's thread).
  EXPECT_EQ(log_.installed, (std::vector<int>{4}));
  ASSERT_EQ(log_.destroyed_on.size(), 1);
  EXPECT_NE(log_.destroyed_on[0], std::this_thread::get_id());
}

TEST_F(EngineReloaderTest, BackToTheSettingsBeingBuilt) {
  auto reloader = MakeReloader();
  log_.hold = true;
  reloader->Want(1);
  ASSERT_TRUE(log_.WaitFor([&] { return log_.built.size() == 1; }));
  reloader->Want(2);
  reloader->Want(1);
  Release();
  ASSERT_TRUE(log_.WaitFor([&] { return log_.installed.size() == 1; }));
  reloader.reset();
  EXPECT_EQ(log_.built, (std::vector<int>{1}));
  EXPECT_EQ(log_.installed, (std::vector<int>{1}));
}

TEST_F(EngineReloaderTest, OffInstallsNoEngine) {
  auto reloader = MakeReloader();
  reloader->Want(1);
  ASSERT_TRUE(log_.WaitFor([&] { return log_.installed.size() == 1; }));
  reloader->Want(std::nullopt);
  ASSERT_TRUE(log_.WaitFor([&] { return log_.installed.size() == 2; }));
  EXPECT_EQ(log_.installed, (std::vector<int>{1, -1}));
  EXPECT_EQ(log_.built, (std::vector<int>{1}));
}

TEST_F(EngineReloaderTest, AFailedBuildKeepsTheEngineInUse) {
  auto reloader = MakeReloader();
  reloader->Want(1);
  ASSERT_TRUE(log_.WaitFor([&] { return log_.installed.size() == 1; }));
  {
    std::lock_guard<std::mutex> lock(log_.mutex);
    log_.fail = true;
  }
  reloader->Want(2);
  ASSERT_TRUE(log_.WaitFor([&] { return log_.built.size() == 2; }));
  reloader.reset();
  EXPECT_EQ(log_.installed, (std::vector<int>{1}));
  EXPECT_EQ(current_->settings, 1);
}

TEST_F(EngineReloaderTest, RetiredEnginesDieOnTheReloaderOnceUnused) {
  auto reloader = MakeReloader();
  reloader->Want(1);
  ASSERT_TRUE(log_.WaitFor([&] { return log_.installed.size() == 1; }));
  std::shared_ptr<Engine> engine;
  {
    std::lock_guard<std::mutex> lock(log_.mutex);
    engine = std::move(current_);
  }
  // Still in a call of someone else's.
  std::shared_ptr<Engine> in_call = engine;
  reloader->Retire(std::move(engine));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  {
    std::lock_guard<std::mutex> lock(log_.mutex);
    EXPECT_TRUE(log_.destroyed_on.empty());
  }
  in_call.reset();
  ASSERT_TRUE(log_.WaitFor([&] { return log_.destroyed_on.size() == 1; }));
  EXPECT_NE(log_.destroyed_on[0], std::this_thread::get_id());
}

}  // namespace
}  // namespace mozc::zen
