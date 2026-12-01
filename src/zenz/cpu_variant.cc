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


#include "zenz/cpu_variant.h"

#include <cstdint>
#include <cstdio>
#include <string>

#include "absl/strings/str_cat.h"

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#include <intrin.h>
#define MOZC_ZENZ_X86 1
#elif defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#define MOZC_ZENZ_X86 1
#endif

namespace mozc::zenz {
namespace {

#ifdef MOZC_ZENZ_X86
struct Regs {
  uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
};

Regs CpuId(uint32_t leaf, uint32_t subleaf = 0) {
  Regs r;
#ifdef _MSC_VER
  int v[4];
  __cpuidex(v, static_cast<int>(leaf), static_cast<int>(subleaf));
  r = {static_cast<uint32_t>(v[0]), static_cast<uint32_t>(v[1]),
       static_cast<uint32_t>(v[2]), static_cast<uint32_t>(v[3])};
#else
  __cpuid_count(leaf, subleaf, r.eax, r.ebx, r.ecx, r.edx);
#endif
  return r;
}

uint64_t XGetBv0() {
#ifdef _MSC_VER
  return _xgetbv(0);
#else
  uint32_t lo, hi;
  __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
  return (static_cast<uint64_t>(hi) << 32) | lo;
#endif
}

bool Bit(uint32_t value, int bit) { return (value >> bit) & 1; }
#endif  // MOZC_ZENZ_X86

}  // namespace

CpuInfo GetCpuInfo() {
  CpuInfo cpu;
#ifdef MOZC_ZENZ_X86
  const Regs r0 = CpuId(0);
  char vendor[13] = {};
  for (int i = 0; i < 4; ++i) {
    vendor[i] = static_cast<char>(r0.ebx >> (8 * i));
    vendor[4 + i] = static_cast<char>(r0.edx >> (8 * i));
    vendor[8 + i] = static_cast<char>(r0.ecx >> (8 * i));
  }
  cpu.vendor = vendor;
  if (r0.eax < 1) return cpu;
  const Regs r1 = CpuId(1);
  const int base_family = (r1.eax >> 8) & 0xF;
  const int base_model = (r1.eax >> 4) & 0xF;
  cpu.family = base_family == 0xF ? base_family + ((r1.eax >> 20) & 0xFF)
                                  : base_family;
  cpu.model = (base_family == 0x6 || base_family == 0xF)
                  ? base_model | (((r1.eax >> 16) & 0xF) << 4)
                  : base_model;
  // The OS must save the registers (XSAVE enabled, XCR0 bits).
  if (!Bit(r1.ecx, 27)) return cpu;  // OSXSAVE
  const uint64_t xcr0 = XGetBv0();
  const bool ymm = (xcr0 & 0x6) == 0x6;
  const bool zmm = (xcr0 & 0xE6) == 0xE6;
  if (r0.eax < 7) return cpu;
  const Regs r7 = CpuId(7);
  cpu.avx2 = ymm && Bit(r1.ecx, 28) /* AVX */ && Bit(r1.ecx, 12) /* FMA */ &&
             Bit(r1.ecx, 29) /* F16C */ && Bit(r7.ebx, 5) /* AVX2 */ &&
             Bit(r7.ebx, 8) /* BMI2 */;
  cpu.avx512 = cpu.avx2 && zmm && Bit(r7.ebx, 16) /* F */ &&
               Bit(r7.ebx, 17) /* DQ */ && Bit(r7.ebx, 28) /* CD */ &&
               Bit(r7.ebx, 30) /* BW */ && Bit(r7.ebx, 31) /* VL */ &&
               Bit(r7.ecx, 1) /* VBMI */ && Bit(r7.ecx, 11) /* VNNI */;
#endif  // MOZC_ZENZ_X86
  return cpu;
}

CpuVariant ChooseCpuVariant(const CpuInfo& cpu) {
  if (!cpu.avx2) return CpuVariant::kNone;
  if (!cpu.avx512) return CpuVariant::kAvx2;
  bool full_speed_avx512 = false;
  if (cpu.vendor == "AuthenticAMD") {
    full_speed_avx512 = cpu.family == 0x1A;  // Zen 5
  } else if (cpu.vendor == "GenuineIntel" && cpu.family == 0x6) {
    switch (cpu.model) {
      case 0x8F:  // Sapphire Rapids
      case 0xCF:  // Emerald Rapids
      case 0xAD:  // Granite Rapids
      case 0xAE:  // Granite Rapids-D
        full_speed_avx512 = true;
        break;
      default:
        break;
    }
  }
  return full_speed_avx512 ? CpuVariant::kAvx512 : CpuVariant::kAvx2;
}

std::string CpuVariantLibrary(CpuVariant variant) {
  const char* name = nullptr;
  switch (variant) {
    case CpuVariant::kAvx2:
      name = "ggml-cpu-haswell";
      break;
    case CpuVariant::kAvx512:
      name = "ggml-cpu-icelake";
      break;
    case CpuVariant::kNone:
      return "";
  }
#ifdef _WIN32
  return absl::StrCat(name, ".dll");
#else
  return absl::StrCat("lib", name, ".so");
#endif
}

std::string DescribeCpu(const CpuInfo& cpu) {
  char buffer[128];
  std::snprintf(buffer, sizeof(buffer),
                "%s family %02Xh model %02Xh, AVX2 %s, AVX-512 %s",
                cpu.vendor.c_str(), cpu.family, cpu.model,
                cpu.avx2 ? "yes" : "no", cpu.avx512 ? "yes" : "no");
  return buffer;
}

}  // namespace mozc::zenz
