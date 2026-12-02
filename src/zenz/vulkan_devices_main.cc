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

// Lists the Vulkan devices as the settings tool offers them (the GPU of
// the AI tab) and which one the engine would use:
//   vulkan_devices_main [NAME [PCI_BUS_ID]]   (the choice; none: automatic)

#include <cstddef>
#include <iostream>
#include <optional>
#include <vector>

#include "zenz/gpu_device.h"
#include "zenz/vulkan_devices.h"

int main(int argc, char** argv) {
  using mozc::zenz::GpuDevice;
  const std::vector<GpuDevice> devices = mozc::zenz::ListVulkanDevices();
  if (devices.empty()) std::cout << "no Vulkan device (or no loader)\n";
  for (size_t i = 0; i < devices.size(); ++i) {
    const GpuDevice& d = devices[i];
    std::cout << i << ": " << d.description << " ["
              << (d.pci_bus_id.empty() ? "no PCI bus id" : d.pci_bus_id)
              << "] "
              << (d.type == GpuDevice::Type::kDiscrete     ? "discrete"
                  : d.type == GpuDevice::Type::kIntegrated ? "integrated"
                                                           : "other")
              << (mozc::zenz::IsUsableGpu(d) ? "" : " (not offered)") << "\n";
  }
  mozc::zenz::GpuChoice choice;
  if (argc > 1) choice.name = argv[1];
  if (argc > 2) choice.pci_bus_id = argv[2];
  bool missing = false;
  const std::optional<size_t> chosen =
      mozc::zenz::ChooseGpuDevice(devices, choice, &missing);
  if (missing) std::cout << "the chosen device is not there: automatic\n";
  if (chosen.has_value()) {
    std::cout << "used: " << *chosen << ": " << devices[*chosen].description
              << "\n";
  } else {
    std::cout << "used: none (the CPU)\n";
  }
  return 0;
}
