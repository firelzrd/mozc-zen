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

#include "gui/config_dialog/zen_npu_boxes.h"

#include "protocol/config.pb.h"
#include "testing/gunit.h"

namespace mozc::gui {
namespace {

TEST(ZenNpuBoxesTest, SupportedShowsTheStoredValues) {
  for (bool speculate : {false, true}) {
    const ZenNpuBoxes on = ZenNpuBoxesShown(true, true, speculate);
    EXPECT_TRUE(on.npu_checked);
    EXPECT_TRUE(on.npu_enabled);
    EXPECT_EQ(on.speculate_checked, speculate);
    EXPECT_TRUE(on.speculate_enabled);
    // NPU off: the second is disabled but keeps showing its value.
    const ZenNpuBoxes off = ZenNpuBoxesShown(true, false, speculate);
    EXPECT_FALSE(off.npu_checked);
    EXPECT_TRUE(off.npu_enabled);
    EXPECT_EQ(off.speculate_checked, speculate);
    EXPECT_FALSE(off.speculate_enabled);
  }
}

TEST(ZenNpuBoxesTest, UnsupportedShowsBothOffAndDisabled) {
  for (bool npu : {false, true}) {
    for (bool speculate : {false, true}) {
      const ZenNpuBoxes b = ZenNpuBoxesShown(false, npu, speculate);
      EXPECT_FALSE(b.npu_checked);
      EXPECT_FALSE(b.npu_enabled);
      EXPECT_FALSE(b.speculate_checked);
      EXPECT_FALSE(b.speculate_enabled);
    }
  }
}

TEST(ZenNpuBoxesTest, UnsupportedKeepsTheStoredValues) {
  for (bool npu : {false, true}) {
    for (bool speculate : {false, true}) {
      config::Config::ZenConfig zen;
      zen.set_npu(npu);
      zen.set_npu_speculate_space(speculate);
      // as the dialog shows them (unchecked)
      ZenNpuBoxesToConfig(false, false, false, &zen);
      EXPECT_EQ(zen.npu(), npu);
      EXPECT_EQ(zen.npu_speculate_space(), speculate);
    }
  }
  config::Config::ZenConfig unset;
  ZenNpuBoxesToConfig(false, false, false, &unset);
  EXPECT_FALSE(unset.has_npu());
  EXPECT_FALSE(unset.has_npu_speculate_space());
  EXPECT_TRUE(unset.npu());  // the defaults
  EXPECT_FALSE(unset.npu_speculate_space());
}

TEST(ZenNpuBoxesTest, SupportedSavesWhatIsShown) {
  config::Config::ZenConfig zen;
  ZenNpuBoxesToConfig(true, false, true, &zen);
  EXPECT_FALSE(zen.npu());
  EXPECT_TRUE(zen.npu_speculate_space());  // kept while disabled
  ZenNpuBoxesToConfig(true, true, false, &zen);
  EXPECT_TRUE(zen.npu());
  EXPECT_FALSE(zen.npu_speculate_space());
}

TEST(ZenTabStateTest, OptionsFollowTheirFeature) {
  ZenTabBoxes b{.npu_supported = true, .zenz = true, .completion = true,
                .auto_commit = true, .voice = true, .npu = true,
                .speculate = true};
  ZenTabState s = ZenTabStateOf(b);
  EXPECT_TRUE(s.completion_enabled);
  EXPECT_TRUE(s.completion_options_enabled);
  EXPECT_TRUE(s.auto_commit_chars_enabled);
  EXPECT_TRUE(s.voice_options_enabled);
  EXPECT_TRUE(s.npu.npu_enabled);
  EXPECT_TRUE(s.npu.speculate_enabled);

  b.completion = false;
  b.auto_commit = false;
  b.voice = false;
  s = ZenTabStateOf(b);
  EXPECT_TRUE(s.completion_enabled);
  EXPECT_FALSE(s.completion_options_enabled);
  EXPECT_FALSE(s.auto_commit_chars_enabled);
  EXPECT_FALSE(s.voice_options_enabled);
}

TEST(ZenTabStateTest, WithoutZenzNothingOfZenz) {
  const ZenTabState s = ZenTabStateOf(
      {.npu_supported = true, .zenz = false, .completion = true, .npu = true,
       .speculate = true});
  EXPECT_FALSE(s.completion_enabled);
  EXPECT_FALSE(s.completion_options_enabled);
  EXPECT_FALSE(s.npu.speculate_enabled);
  // still showing the stored values
  EXPECT_TRUE(s.npu.npu_checked);
  EXPECT_TRUE(s.npu.speculate_checked);
}

TEST(ZenTabStateTest, UseSwitchesLeaveTheAiTabAlone) {
  // An engine's settings can be changed while it is not used (they apply
  // when it next loads).
  const ZenTabState s = ZenTabStateOf(
      {.npu_supported = true, .zenz = false, .completion = false,
       .auto_commit = false, .voice = false, .npu = true, .speculate = true});
  EXPECT_TRUE(s.npu.npu_enabled);
}

TEST(ZenTabStateTest, SpeculationNeedsTheNpu) {
  const ZenTabState s = ZenTabStateOf(
      {.npu_supported = true, .zenz = true, .npu = false, .speculate = true});
  EXPECT_TRUE(s.npu.npu_enabled);
  EXPECT_FALSE(s.npu.speculate_enabled);
  EXPECT_TRUE(s.npu.speculate_checked);
}

TEST(ZenTabStateTest, UnsupportedNpuStaysOffAndDisabled) {
  const ZenTabState s = ZenTabStateOf(
      {.npu_supported = false, .zenz = true, .npu = true, .speculate = true});
  EXPECT_FALSE(s.npu.npu_checked);
  EXPECT_FALSE(s.npu.npu_enabled);
  EXPECT_FALSE(s.npu.speculate_checked);
  EXPECT_FALSE(s.npu.speculate_enabled);
}

}  // namespace
TEST(ZenGpuBoxTest, PresentShowsTheStoredValueAndTheMenuFollows) {
  EXPECT_TRUE(ZenGpuBoxShown(true, true).checked);
  EXPECT_TRUE(ZenGpuBoxShown(true, true).enabled);
  EXPECT_TRUE(ZenGpuBoxShown(true, true).device_enabled);
  EXPECT_FALSE(ZenGpuBoxShown(true, false).checked);
  EXPECT_TRUE(ZenGpuBoxShown(true, false).enabled);
  EXPECT_FALSE(ZenGpuBoxShown(true, false).device_enabled);
}

TEST(ZenGpuBoxTest, AbsentShowsOffAndDisabled) {
  const ZenGpuBox box = ZenGpuBoxShown(false, true);
  EXPECT_FALSE(box.checked);
  EXPECT_FALSE(box.enabled);
  EXPECT_FALSE(box.device_enabled);
  const ZenTabState state =
      ZenTabStateOf({.gpu_present = false, .zenz = true});
  EXPECT_FALSE(state.gpu.enabled);
  EXPECT_FALSE(state.gpu.device_enabled);
}

TEST(ZenGpuBoxTest, AbsentKeepsTheStoredValues) {
  config::Config::ZenConfig zen;
  zen.set_gpu(true);
  zen.set_gpu_device("Radeon");
  zen.set_gpu_device_pci("0000:c5:00.0");
  ZenGpuBoxToConfig(false, false, "", "", &zen);
  EXPECT_TRUE(zen.gpu());
  EXPECT_EQ(zen.gpu_device(), "Radeon");
  EXPECT_EQ(zen.gpu_device_pci(), "0000:c5:00.0");
}

TEST(ZenGpuBoxTest, PresentSavesWhatIsShown) {
  config::Config::ZenConfig zen;
  zen.set_gpu(true);
  ZenGpuBoxToConfig(true, false, "Intel", "0000:00:02.0", &zen);
  EXPECT_FALSE(zen.gpu());
  EXPECT_EQ(zen.gpu_device(), "Intel");
  EXPECT_EQ(zen.gpu_device_pci(), "0000:00:02.0");
}

}  // namespace mozc::gui
