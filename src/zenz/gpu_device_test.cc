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

#include "zenz/gpu_device.h"

#include <optional>
#include <vector>

#include "testing/gunit.h"

namespace mozc::zenz {
namespace {

using Type = GpuDevice::Type;

// Lavapipe as ggml reports it: not integrated, so a discrete "GPU".
constexpr char kLlvmpipe[] = "llvmpipe (LLVM 19.1.7, 256 bits)";
constexpr char kIntel[] = "Intel(R) HD Graphics 615 (KBL GT2)";
constexpr char kRadeon[] = "AMD Radeon 780M Graphics (RADV PHOENIX)";

TEST(GpuDeviceTest, SoftwareRenderers) {
  EXPECT_TRUE(IsSoftwareRenderer(kLlvmpipe));
  EXPECT_TRUE(IsSoftwareRenderer("Lavapipe"));
  EXPECT_TRUE(IsSoftwareRenderer("SwiftShader Device (Subzero)"));
  EXPECT_TRUE(IsSoftwareRenderer("softpipe"));
  EXPECT_FALSE(IsSoftwareRenderer(kIntel));
  EXPECT_FALSE(IsSoftwareRenderer(kRadeon));
  EXPECT_FALSE(IsSoftwareRenderer(""));
}

TEST(GpuDeviceTest, NeverASoftwareRendererOrACpuDevice) {
  // Lavapipe before the integrated GPU, as with $GGML_VK_VISIBLE_DEVICES=0,1
  // on an Intel HD 615 laptop with Mesa's Vulkan drivers.
  const std::vector<GpuDevice> devices = {{kLlvmpipe, Type::kDiscrete},
                                          {kIntel, Type::kIntegrated}};
  EXPECT_EQ(ChooseGpuDevice(devices), 1);
  // A CPU device by type, whatever its name.
  const std::vector<GpuDevice> cpu = {{"Some CPU", Type::kOther},
                                      {kIntel, Type::kIntegrated}};
  EXPECT_EQ(ChooseGpuDevice(cpu), 1);
  // Only software rasterizers: none.
  const std::vector<GpuDevice> software = {
      {kLlvmpipe, Type::kIntegrated},
      {"SwiftShader Device (Subzero)", Type::kDiscrete},
      {"Some CPU", Type::kOther}};
  EXPECT_EQ(ChooseGpuDevice(software), std::nullopt);
}

TEST(GpuDeviceTest, DiscreteFirstThenIntegrated) {
  EXPECT_EQ(ChooseGpuDevice({}), std::nullopt);
  const std::vector<GpuDevice> one = {{kRadeon, Type::kIntegrated}};
  EXPECT_EQ(ChooseGpuDevice(one), 0);
  const std::vector<GpuDevice> mixed = {
      {kIntel, Type::kIntegrated},
      {"NVIDIA GeForce RTX 4060", Type::kDiscrete},
      {"AMD Radeon RX 7600", Type::kDiscrete}};
  EXPECT_EQ(ChooseGpuDevice(mixed), 1);
  const std::vector<GpuDevice> integrated = {{kIntel, Type::kIntegrated},
                                             {kRadeon, Type::kIntegrated}};
  EXPECT_EQ(ChooseGpuDevice(integrated), 0);
}

TEST(GpuDeviceTest, TheChosenDevice) {
  const std::vector<GpuDevice> devices = {
      {kIntel, Type::kIntegrated, "0000:00:02.0"},
      {"NVIDIA GeForce RTX 4060", Type::kDiscrete, "0000:01:00.0"},
      {"NVIDIA GeForce RTX 4060", Type::kDiscrete, "0000:02:00.0"},
      {kLlvmpipe, Type::kDiscrete, ""}};
  bool missing = true;
  // Automatic.
  EXPECT_EQ(ChooseGpuDevice(devices, {}, &missing), 1);
  EXPECT_FALSE(missing);
  // By name.
  EXPECT_EQ(ChooseGpuDevice(devices, {kIntel, ""}, &missing), 0);
  EXPECT_FALSE(missing);
  // Identical cards: by the PCI bus id; another bus (moved): the first.
  EXPECT_EQ(ChooseGpuDevice(devices,
                            {"NVIDIA GeForce RTX 4060", "0000:02:00.0"},
                            &missing),
            2);
  EXPECT_EQ(ChooseGpuDevice(devices,
                            {"NVIDIA GeForce RTX 4060", "0000:05:00.0"},
                            &missing),
            1);
  EXPECT_FALSE(missing);
  // The PCI bus id of another device does not choose it.
  EXPECT_EQ(ChooseGpuDevice(devices, {kIntel, "0000:01:00.0"}, &missing), 0);
  // Not there, or not usable: automatic, and said so.
  EXPECT_EQ(ChooseGpuDevice(devices, {"AMD Radeon RX 7600", ""}, &missing),
            1);
  EXPECT_TRUE(missing);
  EXPECT_EQ(ChooseGpuDevice(devices, {kLlvmpipe, ""}, &missing), 1);
  EXPECT_TRUE(missing);
  EXPECT_EQ(ChooseGpuDevice({}, {kIntel, ""}, &missing), std::nullopt);
  EXPECT_TRUE(missing);
}

}  // namespace
}  // namespace mozc::zenz
