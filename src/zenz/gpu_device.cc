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

#include <cstddef>
#include <optional>

#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"

namespace mozc::zenz {

bool IsSoftwareRenderer(absl::string_view description) {
  for (absl::string_view name :
       {"llvmpipe", "lavapipe", "softpipe", "swiftshader"}) {
    if (absl::StrContainsIgnoreCase(description, name)) return true;
  }
  return false;
}

bool IsUsableGpu(const GpuDevice& device) {
  return device.type != GpuDevice::Type::kOther &&
         !IsSoftwareRenderer(device.description);
}

std::optional<size_t> ChooseGpuDevice(absl::Span<const GpuDevice> devices,
                                      const GpuChoice& choice, bool* missing) {
  if (missing != nullptr) *missing = false;
  if (!choice.name.empty()) {
    std::optional<size_t> named;
    for (size_t i = 0; i < devices.size(); ++i) {
      if (!IsUsableGpu(devices[i]) || devices[i].description != choice.name) {
        continue;
      }
      if (!named.has_value()) named = i;
      if (!choice.pci_bus_id.empty() &&
          devices[i].pci_bus_id == choice.pci_bus_id) {
        return i;
      }
    }
    if (named.has_value()) return named;
    if (missing != nullptr) *missing = true;
  }
  std::optional<size_t> best;
  for (size_t i = 0; i < devices.size(); ++i) {
    if (!IsUsableGpu(devices[i])) continue;
    if (!best.has_value() ||
        (devices[i].type == GpuDevice::Type::kDiscrete &&
         devices[*best].type != GpuDevice::Type::kDiscrete)) {
      best = i;
    }
  }
  return best;
}

}  // namespace mozc::zenz
