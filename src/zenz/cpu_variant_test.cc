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

#include "testing/gunit.h"

namespace mozc::zenz {
namespace {

CpuInfo Cpu(const char* vendor, int family, int model, bool avx512) {
  return {.vendor = vendor,
          .family = family,
          .model = model,
          .avx2 = true,
          .avx512 = avx512};
}

TEST(CpuVariantTest, Avx512OnlyWhereItRunsAtFullSpeed) {
  // AMD Zen 5.
  EXPECT_EQ(ChooseCpuVariant(Cpu("AuthenticAMD", 0x1A, 0x44, true)),
            CpuVariant::kAvx512);
  // Intel Sapphire, Emerald and Granite Rapids.
  for (int model : {0x8F, 0xCF, 0xAD, 0xAE}) {
    EXPECT_EQ(ChooseCpuVariant(Cpu("GenuineIntel", 0x6, model, true)),
              CpuVariant::kAvx512)
        << model;
  }
}

TEST(CpuVariantTest, Avx2Elsewhere) {
  // AMD Zen 4 (8845HS: family 19h model 75h), Zen 3.
  EXPECT_EQ(ChooseCpuVariant(Cpu("AuthenticAMD", 0x19, 0x75, true)),
            CpuVariant::kAvx2);
  EXPECT_EQ(ChooseCpuVariant(Cpu("AuthenticAMD", 0x19, 0x21, false)),
            CpuVariant::kAvx2);
  // Intel Skylake-X / Cascade Lake (55h), Ice Lake (6Ah, 7Eh), Alder Lake.
  for (int model : {0x55, 0x6A, 0x7E, 0x97}) {
    EXPECT_EQ(ChooseCpuVariant(Cpu("GenuineIntel", 0x6, model, true)),
              CpuVariant::kAvx2)
        << model;
  }
  // Unknown vendors.
  EXPECT_EQ(ChooseCpuVariant(Cpu("HygonGenuine", 0x18, 0x1, true)),
            CpuVariant::kAvx2);
}

TEST(CpuVariantTest, ListedCpuWithoutAvx512) {
  // AVX-512 off (e.g. by the OS or a hypervisor): AVX2.
  EXPECT_EQ(ChooseCpuVariant(Cpu("AuthenticAMD", 0x1A, 0x44, false)),
            CpuVariant::kAvx2);
}

TEST(CpuVariantTest, NoAvx2) {
  CpuInfo cpu = Cpu("GenuineIntel", 0x6, 0x3A, false);
  cpu.avx2 = false;
  EXPECT_EQ(ChooseCpuVariant(cpu), CpuVariant::kNone);
  EXPECT_EQ(CpuVariantLibrary(CpuVariant::kNone), "");
}

TEST(CpuVariantTest, Library) {
#ifdef _WIN32
  EXPECT_EQ(CpuVariantLibrary(CpuVariant::kAvx2), "ggml-cpu-haswell.dll");
  EXPECT_EQ(CpuVariantLibrary(CpuVariant::kAvx512), "ggml-cpu-icelake.dll");
#else
  EXPECT_EQ(CpuVariantLibrary(CpuVariant::kAvx2), "libggml-cpu-haswell.so");
  EXPECT_EQ(CpuVariantLibrary(CpuVariant::kAvx512), "libggml-cpu-icelake.so");
#endif
}

TEST(CpuVariantTest, ThisCpu) {
  const CpuInfo cpu = GetCpuInfo();
  EXPECT_FALSE(DescribeCpu(cpu).empty());
  // Mozc Zen needs AVX2, as the machines that build and test it.
  EXPECT_TRUE(cpu.avx2) << DescribeCpu(cpu);
}

}  // namespace
}  // namespace mozc::zenz
