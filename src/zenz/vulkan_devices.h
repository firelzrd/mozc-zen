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

#ifndef MOZC_ZENZ_VULKAN_DEVICES_H_
#define MOZC_ZENZ_VULKAN_DEVICES_H_

// The Vulkan GPUs of this machine, as ggml's Vulkan backend sees them (by
// default: the discrete and integrated GPUs, by their Vulkan names), for
// the settings tool's choice of the GPU, without llama.cpp: the Vulkan
// loader (libvulkan.so.1, vulkan-1.dll) is loaded at run time, so a
// machine without one simply has no devices.

#include <vector>

#include "zenz/gpu_device.h"

namespace mozc::zenz {

// The Vulkan devices in Vulkan's order, typed as ggml takes them by
// default (discrete and integrated GPUs; any other type, virtual GPUs and
// CPU devices such as lavapipe, is kOther), with their PCI bus ids where
// the driver tells them (VK_EXT_pci_bus_info); empty without a Vulkan
// loader or device. The caller keeps the usable ones as the engine does
// (IsUsableGpu, which also leaves out software rasterizers by name).
std::vector<GpuDevice> ListVulkanDevices();

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_VULKAN_DEVICES_H_
