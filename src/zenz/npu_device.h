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

// The system's NPU, as Mozc Zen's NPU engines know it (AMD XDNA). Two
// questions, kept apart so that a platform can gain NPU support by
// answering each: is the device there (NpuGeneration), and does this build
// have engines to run on it (NpuEnginesBuilt). Linux answers both today;
// on Windows the engines are not built yet, and the device is not looked
// for (the same PCI ids can be read there through SetupAPI when they are).

#ifndef MOZC_ZENZ_NPU_DEVICE_H_
#define MOZC_ZENZ_NPU_DEVICE_H_

#include <string>

namespace mozc::zenz {

// The generation of the system's NPU, which the engines are built for:
// "xdna1" (PCI 1022:1502; Phoenix, Hawk Point), "xdna2" (1022:17f0; Strix,
// Krackan and later), else "unknown" (no NPU, another one, or a platform
// where it is not looked for).
std::string NpuGeneration();

// Whether this build has NPU engines (and their loader) for its platform.
bool NpuEnginesBuilt();

// Whether NPU acceleration can be used here: engines built, and an NPU of a
// generation they are built for.
bool HasSupportedNpu();

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_NPU_DEVICE_H_
