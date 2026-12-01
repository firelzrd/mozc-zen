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

// Packs a GGUF model's weights for the NPU engine (zenz/npu_pack.h) into
// OUT_DIR/weights.bin and OUT_DIR/embed.bin, as the reference packer
// (experiments/npu/zenz_npu.py --pack on the npu branch) writes them, to
// compare them byte for byte.
//
//   npu_pack_main MODEL.gguf OUT_DIR [COLUMNS (4)]
//   (build: build.sh LLAMA_PREFIX OUT)

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <tuple>
#include <vector>

#include "zenz/npu_pack.h"
#include "zenz/npu_weights.h"

int main(int argc, char** argv) {
  if (argc != 3 && argc != 4) {
    std::fprintf(stderr, "usage: %s MODEL.gguf OUT_DIR [COLUMNS]\n", argv[0]);
    return 2;
  }
  namespace npu = mozc::zenz::npu;
  const auto t0 = std::chrono::steady_clock::now();
  npu::Shape shape;
  std::string error;
  if (argc == 4) shape.columns = std::atoi(argv[3]);
  if (!npu::ReadShape(argv[1], &shape, &error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 1;
  }
  std::vector<uint8_t> blob(shape.BlobBytes());
  std::vector<float> embed(shape.EmbedFloats());
  if (!npu::PackFromGguf(argv[1], shape, blob.data(), embed.data(), &error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 1;
  }
  const double ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0).count();
  const std::string dir = argv[2];
  for (const auto& [name, data, size] :
       {std::tuple<std::string, const void*, size_t>{"weights.bin", blob.data(), blob.size()},
        {"embed.bin", embed.data(), embed.size() * 4}}) {
    std::FILE* f = std::fopen((dir + "/" + name).c_str(), "wb");
    if (!f || std::fwrite(data, 1, size, f) != size) return 1;
    std::fclose(f);
  }
  std::printf("%d layers, d %d, %d heads: weights %zu bytes, embeddings %zu floats; packed in %.0f ms\n",
              shape.layers, shape.d, shape.heads, blob.size(), embed.size(), ms);
  return 0;
}
