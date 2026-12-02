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

#include "zen/engine_settings.h"

#include <cstdlib>
#include <optional>
#include <string>
#include <utility>

#include "testing/gunit.h"
#include "zen/zen_settings.h"

namespace mozc::zen {
namespace {

class EngineSettingsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The models named by the environment (not looked for on disk).
    setenv("MOZC_ZENZ_MODEL", "/models/zenz.gguf", 1);
    setenv("MOZC_ZEN_VOICE_MODEL", "/models/reazon-k2", 1);
    for (const char* name :
         {"MOZC_ZENZ_THREADS", "MOZC_ZENZ_GPU", "MOZC_ZENZ_NPU"}) {
      unsetenv(name);
    }
  }
  void TearDown() override {
    unsetenv("MOZC_ZENZ_MODEL");
    unsetenv("MOZC_ZEN_VOICE_MODEL");
  }

  // What ReadZenSettings() gives for the default config.
  static ZenSettings Defaults() {
    return {{"live_conversion", "1"},
            {"zenz", "1"},
            {"zenz_model", "small"},
            {"zenz_gpu", "0"},
            {"zenz_npu", "1"},
            {"zenz_npu_speculate", "1"},
            {"zenz_npu_speculation_delay_ms", "0"},
            {"completion", "1"},
            {"completion_threshold", "0.050000"},
            {"voice", "1"},
            {"voice_hold_ms", "250"},
            {"voice_threads", "2"},
            {"voice_min_level", "0.016000"}};
  }
};

TEST_F(EngineSettingsTest, SettingsReadAtEachUseReloadNothing) {
  const ZenSettings defaults = Defaults();
  const auto zenz = ZenzEngineSettingsOf(defaults);
  const auto voice = VoiceEngineSettingsOf(defaults);
  ASSERT_TRUE(zenz.has_value());
  ASSERT_TRUE(voice.has_value());
  // The Mozc Zen tab but its use switches, and other settings; also the
  // switches the engines followed before 1.2.0 (no more read).
  for (const auto& [name, value] :
       {std::pair<const char*, const char*>{"live_conversion", "0"},
        {"zenz_npu_speculate", "0"},
        {"completion", "0"},
        {"completion_threshold", "0.2"},
        {"voice_hold_ms", "500"},
        {"zenz_available", "0"},
        {"voice_available", "0"},
        {"voice_min_level", "0.1"},
        {"candidate_page_size", "5"}}) {
    ZenSettings changed = defaults;
    changed[name] = value;
    EXPECT_EQ(ZenzEngineSettingsOf(changed), zenz) << name;
    EXPECT_EQ(VoiceEngineSettingsOf(changed), voice) << name;
  }
}

TEST_F(EngineSettingsTest, TheAiTabsSettingsReloadTheirEngine) {
  const ZenSettings defaults = Defaults();
  const auto zenz = ZenzEngineSettingsOf(defaults);
  const auto voice = VoiceEngineSettingsOf(defaults);
  for (const auto& [name, value] :
       {std::pair<const char*, const char*>{"zenz_threads", "3"},
        {"zenz_gpu", "1"},
        {"zenz_npu", "0"},
        {"zenz_npu_speculation_delay_ms", "100"}}) {
    ZenSettings changed = defaults;
    changed[name] = value;
    EXPECT_NE(ZenzEngineSettingsOf(changed), zenz) << name;
    EXPECT_EQ(VoiceEngineSettingsOf(changed), voice) << name;
  }
  ZenSettings changed = defaults;
  changed["voice_threads"] = "4";
  EXPECT_EQ(ZenzEngineSettingsOf(changed), zenz);
  ASSERT_TRUE(VoiceEngineSettingsOf(changed).has_value());
  EXPECT_EQ(VoiceEngineSettingsOf(changed)->threads, 4);
}

TEST_F(EngineSettingsTest, TheGpuDeviceMattersOnTheGpuOnly) {
  ZenSettings settings = Defaults();
  settings["zenz_gpu_device"] = "AMD Radeon 780M (RADV PHOENIX)";
  settings["zenz_gpu_device_pci"] = "0000:65:00.0";
  EXPECT_EQ(ZenzEngineSettingsOf(settings), ZenzEngineSettingsOf(Defaults()));
  settings["zenz_gpu"] = "1";
  ZenSettings automatic = Defaults();
  automatic["zenz_gpu"] = "1";
  const auto zenz = ZenzEngineSettingsOf(settings);
  ASSERT_TRUE(zenz.has_value());
  EXPECT_NE(zenz, ZenzEngineSettingsOf(automatic));
  EXPECT_EQ(zenz->gpu_device, "AMD Radeon 780M (RADV PHOENIX)");
  EXPECT_EQ(zenz->gpu_device_pci, "0000:65:00.0");
  settings["zenz_gpu_device_pci"] = "0000:66:00.0";
  EXPECT_NE(ZenzEngineSettingsOf(settings), zenz);
}

TEST_F(EngineSettingsTest, AnEngineIsWantedOnlyWhileUsed) {
  for (const bool zenz : {false, true}) {
    for (const bool voice : {false, true}) {
      ZenSettings settings = Defaults();
      settings["zenz"] = zenz ? "1" : "0";
      settings["voice"] = voice ? "1" : "0";
      EXPECT_EQ(ZenzEngineSettingsOf(settings).has_value(), zenz);
      EXPECT_EQ(VoiceEngineSettingsOf(settings).has_value(), voice);
    }
  }
}

TEST_F(EngineSettingsTest, EachEngineFollowsOnlyItsOwnSwitch) {
  const ZenSettings defaults = Defaults();
  const auto zenz = ZenzEngineSettingsOf(defaults);
  const auto voice = VoiceEngineSettingsOf(defaults);
  // Neural conversion off: no zenz, the same speech recognition.
  ZenSettings settings = defaults;
  settings["zenz"] = "0";
  EXPECT_EQ(ZenzEngineSettingsOf(settings), std::nullopt);
  EXPECT_EQ(VoiceEngineSettingsOf(settings), voice);
  // And the other way round.
  settings = defaults;
  settings["voice"] = "0";
  EXPECT_EQ(ZenzEngineSettingsOf(settings), zenz);
  EXPECT_EQ(VoiceEngineSettingsOf(settings), std::nullopt);
}

TEST_F(EngineSettingsTest, TheAiTabsSettingsOfAnEngineNotUsedReloadNothing) {
  ZenSettings settings = Defaults();
  settings["zenz"] = "0";
  settings["voice"] = "0";
  for (const auto& [name, value] :
       {std::pair<const char*, const char*>{"zenz_threads", "3"},
        {"zenz_gpu", "1"},
        {"zenz_npu", "0"},
        {"zenz_model", "xsmall"},
        {"voice_threads", "4"}}) {
    ZenSettings changed = settings;
    changed[name] = value;
    EXPECT_EQ(ZenzEngineSettingsOf(changed), std::nullopt) << name;
    EXPECT_EQ(VoiceEngineSettingsOf(changed), std::nullopt) << name;
  }
}

TEST_F(EngineSettingsTest, TheEnvironmentWins) {
  ZenSettings settings = Defaults();
  setenv("MOZC_ZENZ_GPU", "1", 1);
  setenv("MOZC_ZENZ_NPU", "/npu", 1);
  setenv("MOZC_ZENZ_THREADS", "6", 1);
  auto zenz = ZenzEngineSettingsOf(settings);
  ASSERT_TRUE(zenz.has_value());
  EXPECT_TRUE(zenz->gpu);
  EXPECT_TRUE(zenz->npu);
  EXPECT_EQ(zenz->npu_root, "/npu");
  EXPECT_EQ(zenz->threads, 6);
  EXPECT_EQ(zenz->model_path, "/models/zenz.gguf");
  // The model is the environment's whatever the variant chosen.
  settings["zenz_model"] = "xsmall";
  settings["zenz_gpu"] = "0";
  EXPECT_EQ(ZenzEngineSettingsOf(settings), zenz);
  // A thread count set in the settings goes before the environment's.
  settings["zenz_threads"] = "2";
  EXPECT_EQ(ZenzEngineSettingsOf(settings)->threads, 2);
  unsetenv("MOZC_ZENZ_GPU");
  unsetenv("MOZC_ZENZ_NPU");
  unsetenv("MOZC_ZENZ_THREADS");
}

}  // namespace
}  // namespace mozc::zen
