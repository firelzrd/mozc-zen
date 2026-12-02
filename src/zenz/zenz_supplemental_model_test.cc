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

#include "zenz/zenz_supplemental_model.h"

#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/notification.h"
#include "prediction/result.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "testing/gunit.h"

namespace mozc::zenz {
namespace {

ConversionRequest RequestWith(const config::Config& config,
                              const commands::Request& request) {
  return ConversionRequestBuilder()
      .SetConfig(config)
      .SetRequest(request)
      .Build();
}

// Space computed ahead follows the user's setting in the session's config
// as it is, request by request: turning it off or on needs no restart.
TEST(ZenzSupplementalModelTest, SpeculationFollowsTheConfigLive) {
  config::Config config;
  const commands::Request request;
  EXPECT_FALSE(ZenzSupplementalModel::SpeculationRequested(
      RequestWith(config, request)));  // the default
  config.mutable_zen_config()->set_npu_speculate_space(true);
  EXPECT_TRUE(ZenzSupplementalModel::SpeculationRequested(
      RequestWith(config, request)));
  config.mutable_zen_config()->set_npu_speculate_space(false);
  EXPECT_FALSE(ZenzSupplementalModel::SpeculationRequested(
      RequestWith(config, request)));
}

// A session uses zenz only with the mark ApplyZenRequest sets from the
// user's switch.
TEST(ZenzSupplementalModelTest, RequestedByTheUsersSwitch) {
  const config::Config config;
  commands::Request request;
  EXPECT_FALSE(
      ZenzSupplementalModel::Requested(RequestWith(config, request)));
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  EXPECT_TRUE(ZenzSupplementalModel::Requested(RequestWith(config, request)));
}

// While the model loads (on its own thread) zenz gives nothing: Mozc's
// results stay, no completion is asked; the creation does not wait.
TEST(ZenzSupplementalModelTest, NothingFromZenzWhileLoading) {
  absl::Notification release;
  const auto start = std::chrono::steady_clock::now();
  auto zenz = ZenzSupplementalModel::CreateLoading(
      [&release]() -> absl::StatusOr<std::unique_ptr<ZenzModel>> {
        release.WaitForNotification();
        return absl::UnavailableError("no model in this test");
      },
      ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  EXPECT_LT(std::chrono::steady_clock::now() - start,
            std::chrono::milliseconds(500));
  EXPECT_FALSE(zenz->IsAvailable());
  zenz->SetUpdateCallback([] {});  // wanted while loading: no worker yet

  commands::Request request;
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  const ConversionRequest conversion =
      RequestWith(config::Config(), request);
  std::vector<prediction::Result> results(1);
  results[0].key = "かな";
  results[0].value = "仮名";
  zenz->PostCorrect(conversion, results);
  ASSERT_EQ(results.size(), 1);
  EXPECT_EQ(results[0].value, "仮名");
  EXPECT_FALSE(zenz->LiveDisplay(conversion, results[0], true).has_value());
  EXPECT_FALSE(zenz->LiveConvert(conversion, results[0]).has_value());
  bool answered = false;
  zenz->RequestCompletion("", "かな", "かな",
                          [&answered](ZenzSupplementalModel::Completion) {
                            answered = true;
                          });
  release.Notify();
  zenz.reset();  // joins the loader
  EXPECT_FALSE(answered);
}

// Destroyed while still loading: waits for the load and starts nothing.
TEST(ZenzSupplementalModelTest, DestroyedWhileLoading) {
  bool loaded = false;
  auto zenz = ZenzSupplementalModel::CreateLoading(
      [&loaded]() -> absl::StatusOr<std::unique_ptr<ZenzModel>> {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        loaded = true;
        return std::unique_ptr<ZenzModel>();  // none: stays unavailable
      },
      ZenzSupplementalModel::Options());
  zenz->SetUpdateCallback([] {});
  zenz.reset();
  EXPECT_TRUE(loaded);
}

// With a real model ($MOZC_ZENZ_TEST_MODEL, e.g. zenz-xsmall.gguf): first
// nothing, then zenz's answers once it is loaded.
TEST(ZenzSupplementalModelTest, AnswersOnceLoaded) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  const auto start = std::chrono::steady_clock::now();
  auto zenz = ZenzSupplementalModel::CreateFromFileLoading(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  EXPECT_LT(std::chrono::steady_clock::now() - start,
            std::chrono::milliseconds(100));
  EXPECT_FALSE(zenz->IsAvailable());
  zenz->SetUpdateCallback([] {});
  for (int i = 0; i < 600 && !zenz->IsAvailable(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  ASSERT_TRUE(zenz->IsAvailable());
  absl::Notification done;
  zenz->RequestCompletion(
      "今日は", "いい", "いい",
      [&done](ZenzSupplementalModel::Completion) { done.Notify(); },
      /*threshold=*/0.0);
  EXPECT_TRUE(done.WaitForNotificationWithTimeout(absl::Seconds(60)));
}

// Put out of use (StopBackground) with background work queued and running:
// the warm-up is cancelled, the completion waiting is dropped (answered with
// none) and none is taken any more, so the model is destroyed at once.
// With a real model ($MOZC_ZENZ_TEST_MODEL).
TEST(ZenzSupplementalModelTest, StopBackgroundDropsQueuedWork) {
  const char* path = std::getenv("MOZC_ZENZ_TEST_MODEL");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "no MOZC_ZENZ_TEST_MODEL";
  }
  ZenzModel::Options model_options;
  model_options.n_threads = 2;
  auto zenz = ZenzSupplementalModel::CreateFromFile(
      path, model_options, ZenzSupplementalModel::Options());
  ASSERT_NE(zenz, nullptr);
  int calls = 0;
  bool answered = false;
  // Starts the worker (its warm-up first); the completion waits behind it.
  zenz->RequestCompletion(
      "今日は", "いい", "いい",
      [&](ZenzSupplementalModel::Completion completion) {
        ++calls;
        answered = !completion.value.empty();
      },
      /*threshold=*/0.0);
  zenz->StopBackground();
  EXPECT_EQ(calls, 1);
  EXPECT_FALSE(answered);
  EXPECT_FALSE(zenz->IsBackgroundBusy());
  // Asked again: nothing is queued (and no answer comes).
  zenz->RequestCompletion("今日は", "いい", "いい",
                          [&](ZenzSupplementalModel::Completion) { ++calls; },
                          /*threshold=*/0.0);
  EXPECT_FALSE(zenz->IsBackgroundBusy());
  zenz->SetUpdateCallback([] {});  // no more callbacks
  const auto start = std::chrono::steady_clock::now();
  zenz.reset();  // joins the worker, whose warm-up was cancelled
  EXPECT_LT(std::chrono::steady_clock::now() - start,
            std::chrono::milliseconds(200));
  EXPECT_EQ(calls, 1);
}

}  // namespace
}  // namespace mozc::zenz
