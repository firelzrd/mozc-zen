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

#ifndef MOZC_ZENZ_GPU_DEVICE_H_
#define MOZC_ZENZ_GPU_DEVICE_H_

#include <cstddef>
#include <optional>
#include <string>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"

namespace mozc::zenz {

// Which Vulkan device runs zenz when GPU acceleration is on: a discrete GPU
// first, else an integrated one, never a CPU (software) device. ggml reports
// every Vulkan device that is not integrated as a GPU, software rasterizers
// too (Mesa's lavapipe, named "llvmpipe (LLVM ...)", or SwiftShader), which
// are far slower than the CPU backend. ggml leaves them out unless
// $GGML_VK_VISIBLE_DEVICES is set (and our llama.cpp patch leaves them out
// then too), but they are skipped here as well.
struct GpuDevice {
  enum class Type {
    kDiscrete,    // GGML_BACKEND_DEVICE_TYPE_GPU
    kIntegrated,  // GGML_BACKEND_DEVICE_TYPE_IGPU
    kOther,       // CPU, accelerator or anything else
  };
  std::string description;  // "AMD Radeon 780M Graphics (RADV PHOENIX)"
  Type type = Type::kOther;
};

// Whether `description` names a software rasterizer (llvmpipe, lavapipe,
// softpipe, SwiftShader), ignoring case.
bool IsSoftwareRenderer(absl::string_view description);

// Whether zenz may run on `device`: a GPU that is not a software rasterizer.
bool IsUsableGpu(const GpuDevice& device);

// The index in `devices` of the device to use, or nullopt if none may be.
std::optional<size_t> ChooseGpuDevice(absl::Span<const GpuDevice> devices);

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_GPU_DEVICE_H_
