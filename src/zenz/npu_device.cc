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

#include "zenz/npu_device.h"

#include <cstdio>
#include <string>

namespace mozc::zenz {

namespace {

// (shared by the platforms that look for the device by its PCI id)
[[maybe_unused]] std::string GenerationOfDeviceId(unsigned id) {
  if (id == 0x1502) return "xdna1";
  if (id == 0x17f0) return "xdna2";
  return "unknown";
}

}  // namespace

std::string NpuGeneration() {
#ifdef __linux__
  // amdxdna's first accel device.
  std::FILE* f = std::fopen("/sys/class/accel/accel0/device/device", "r");
  if (!f) return "unknown";
  unsigned id = 0;
  const bool ok = std::fscanf(f, "%x", &id) == 1;
  std::fclose(f);
  if (!ok) return "unknown";
  return GenerationOfDeviceId(id);
#else   // __linux__
  return "unknown";
#endif  // __linux__
}

bool NpuEnginesBuilt() {
#ifdef __linux__
  return true;
#else   // __linux__
  return false;
#endif  // __linux__
}

bool HasSupportedNpu() {
  return NpuEnginesBuilt() && NpuGeneration() != "unknown";
}

}  // namespace mozc::zenz
