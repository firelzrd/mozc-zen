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


#ifndef MOZC_ZENZ_CPU_VARIANT_H_
#define MOZC_ZENZ_CPU_VARIANT_H_

#include <string>

namespace mozc::zenz {

// Which build of llama.cpp's CPU backend (ggml-cpu) runs zenz. Two are
// shipped: AVX2 (ggml's "haswell": AVX2, FMA, F16C, BMI2), the minimum, and
// AVX-512 (ggml's "icelake": AVX-512 F/CD/VL/DQ/BW/VBMI/VNNI).
//
// AVX-512 is chosen by our own list, not by what the CPU supports: only on
// CPUs where it runs at full clock and full width, AMD Zen 5 (family 1Ah) and
// Intel Sapphire Rapids (06_8F), Emerald Rapids (06_CF) and Granite Rapids
// (06_AD, 06_AE). Zen 4 (double-pumped 256-bit units), Skylake-X, Cascade
// Lake and Ice Lake (frequency penalty) and any unknown CPU get AVX2.
enum class CpuVariant {
  kNone,    // no AVX2: zenz cannot run
  kAvx2,
  kAvx512,
};

struct CpuInfo {
  std::string vendor;  // "AuthenticAMD", "GenuineIntel", ...
  int family = 0;      // display family (base + extended)
  int model = 0;       // display model (with the extended model)
  bool avx2 = false;    // AVX2, FMA, F16C, BMI2 with the OS saving YMM
  bool avx512 = false;  // the icelake set with the OS saving ZMM
};

// The CPU running this process (all false off x86-64).
CpuInfo GetCpuInfo();

CpuVariant ChooseCpuVariant(const CpuInfo& cpu);

// The file name of the backend library of `variant` ("libggml-cpu-haswell.so"
// / "ggml-cpu-haswell.dll"); empty for kNone.
std::string CpuVariantLibrary(CpuVariant variant);

// "AuthenticAMD family 19h model 75h, AVX2 yes, AVX-512 yes" and so on.
std::string DescribeCpu(const CpuInfo& cpu);

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_CPU_VARIANT_H_
