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

CpuInfo Cpu(const char* vendor, int family, int model, bool avx2) {
  return {.vendor = vendor, .family = family, .model = model, .avx2 = avx2};
}

TEST(CpuVariantTest, Avx2OnEveryCpuWithIt) {
  // AMD Zen 5 and Zen 4 (both with AVX-512), Zen 3.
  for (int family_model : {0x1A44, 0x1975, 0x1921}) {
    EXPECT_EQ(ChooseCpuVariant(Cpu("AuthenticAMD", family_model >> 8,
                                   family_model & 0xFF, true)),
              CpuVariant::kAvx2)
        << family_model;
  }
  // Intel Sapphire Rapids, Ice Lake, Skylake-X, Alder Lake.
  for (int model : {0x8F, 0x6A, 0x55, 0x97}) {
    EXPECT_EQ(ChooseCpuVariant(Cpu("GenuineIntel", 0x6, model, true)),
              CpuVariant::kAvx2)
        << model;
  }
  // Unknown vendors.
  EXPECT_EQ(ChooseCpuVariant(Cpu("HygonGenuine", 0x18, 0x1, true)),
            CpuVariant::kAvx2);
}

TEST(CpuVariantTest, NoAvx2) {
  EXPECT_EQ(ChooseCpuVariant(Cpu("GenuineIntel", 0x6, 0x3A, false)),
            CpuVariant::kNone);
  EXPECT_EQ(CpuVariantLibrary(CpuVariant::kNone), "");
}

TEST(CpuVariantTest, Library) {
#ifdef _WIN32
  EXPECT_EQ(CpuVariantLibrary(CpuVariant::kAvx2), "ggml-cpu-haswell.dll");
#else
  EXPECT_EQ(CpuVariantLibrary(CpuVariant::kAvx2), "libggml-cpu-haswell.so");
#endif
}

TEST(CpuVariantTest, Describe) {
  EXPECT_EQ(DescribeCpu(Cpu("AuthenticAMD", 0x19, 0x75, true)),
            "AuthenticAMD family 19h model 75h, AVX2 yes");
}

TEST(CpuVariantTest, ThisCpu) {
  const CpuInfo cpu = GetCpuInfo();
  EXPECT_FALSE(DescribeCpu(cpu).empty());
  // Mozc Zen needs AVX2, as the machines that build and test it.
  EXPECT_TRUE(cpu.avx2) << DescribeCpu(cpu);
}

}  // namespace
}  // namespace mozc::zenz
