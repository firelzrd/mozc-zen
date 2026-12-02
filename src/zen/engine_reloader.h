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

#ifndef MOZC_ZEN_ENGINE_RELOADER_H_
#define MOZC_ZEN_ENGINE_RELOADER_H_

// Builds an engine (a model and what runs it) for its settings on a thread
// of its own and hands it over once it is ready, so that a change of the
// settings applies without the caller waiting: the engine in use keeps
// serving meanwhile. Only the latest settings are built: settings wanted
// while a build runs replace any not yet started, and a build that has
// become stale is thrown away when it finishes (a model load cannot be cut
// short). One build at a time, so loads never pile up.
//
// Threads: Want() and Retire() may be called from any thread; Build,
// Install and the destructors of the engines built or retired run on the
// reloader's thread. The reloader owns the engine being built and the
// retired ones; the engine in use belongs to Install's receiver.

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace mozc {
namespace zen {

template <typename Settings, typename Engine>
class EngineReloader {
 public:
  // Builds the engine for the settings with its model loaded (blocking);
  // nullptr if it cannot.
  using Build = std::function<std::unique_ptr<Engine>(const Settings&)>;
  // Takes the engine built for the settings wanted now, or nullptr when no
  // engine is wanted (switched off). Not called when a build fails: the
  // engine in use stays.
  using Install = std::function<void(std::shared_ptr<Engine>)>;

  EngineReloader(Build build, Install install)
      : build_(std::move(build)), install_(std::move(install)) {
    thread_ = std::thread([this] { Loop(); });
  }

  EngineReloader(const EngineReloader&) = delete;
  EngineReloader& operator=(const EngineReloader&) = delete;

  // Waits for a build that runs (it cannot be cut short), then destroys
  // the retired engines.
  ~EngineReloader() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_ = true;
    }
    changed_.notify_all();
    thread_.join();
  }

  // The settings wanted from now on; nullopt: no engine. Returns at once.
  // Settings equal to the ones wanted last change nothing.
  void Want(std::optional<Settings> settings) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (wanted_ == settings) return;
      wanted_ = std::move(settings);
    }
    changed_.notify_all();
  }

  // Destroys `engine` on the reloader's thread once no one else holds it
  // (an engine's destructor may wait for its threads).
  void Retire(std::shared_ptr<Engine> engine) {
    if (engine == nullptr) return;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      retired_.push_back(std::move(engine));
    }
    changed_.notify_all();
  }

 private:
  void Loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
      auto work = [this] { return stop_ || wanted_ != built_; };
      if (retired_.empty()) {
        changed_.wait(lock, [&] { return work() || !retired_.empty(); });
      } else if (!work()) {
        // A retired engine may still be in a call: looked at again shortly
        // (its users hold it only for a call).
        changed_.wait_for(lock, std::chrono::milliseconds(10), work);
      }
      DestroyRetired(lock, /*all=*/stop_);
      if (stop_) return;
      if (wanted_ == built_) continue;
      const std::optional<Settings> settings = wanted_;
      lock.unlock();
      std::shared_ptr<Engine> engine;
      if (settings.has_value()) engine = build_(*settings);
      lock.lock();
      if (stop_ || wanted_ != settings) {
        // Stale (or shutting down): thrown away, never installed.
        lock.unlock();
        engine.reset();
        lock.lock();
        continue;
      }
      built_ = settings;
      if (settings.has_value() && engine == nullptr) continue;  // failed
      lock.unlock();
      install_(std::move(engine));
      lock.lock();
    }
  }

  // Destroys the retired engines no one else holds (`all`: every one)
  // with the lock released.
  void DestroyRetired(std::unique_lock<std::mutex>& lock, bool all) {
    std::vector<std::shared_ptr<Engine>> unused;
    for (auto it = retired_.begin(); it != retired_.end();) {
      if (all || it->use_count() == 1) {
        unused.push_back(std::move(*it));
        it = retired_.erase(it);
      } else {
        ++it;
      }
    }
    if (unused.empty()) return;
    lock.unlock();
    unused.clear();
    lock.lock();
  }

  const Build build_;
  const Install install_;
  std::mutex mutex_;
  std::condition_variable changed_;
  // Guarded by mutex_.
  bool stop_ = false;
  std::optional<Settings> wanted_;
  // The settings of the engine installed last (nullopt: none); written by
  // the reloader's thread.
  std::optional<Settings> built_;
  std::vector<std::shared_ptr<Engine>> retired_;
  // Last: started when the rest is ready.
  std::thread thread_;
};

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ENGINE_RELOADER_H_
