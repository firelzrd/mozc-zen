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

#include "zenz/npu_pack.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mozc::zenz::npu {
namespace {

constexpr int kBlock = 32;  // q8_0 block

// float32 -> float16 -> float32, rounding to nearest even (as numpy).
float RoundToHalf(float x) {
  uint32_t u;
  std::memcpy(&u, &x, 4);
  const uint32_t sign = u & 0x80000000u;
  const uint32_t abs = u & 0x7fffffffu;
  uint32_t h;  // the half's bits without the sign
  if (abs >= 0x7f800000u) {
    h = abs > 0x7f800000u ? 0x7e00u : 0x7c00u;  // NaN, infinity
  } else if (abs >= 0x477ff000u) {
    h = 0x7c00u;  // rounds to infinity (>= 65520)
  } else if (abs >= 0x38800000u) {  // normal half
    const uint32_t mant = abs & 0x7fffffu;
    uint32_t e = (abs >> 23) - 127 + 15;
    uint32_t m = mant >> 13;
    const uint32_t rest = mant & 0x1fffu;
    if (rest > 0x1000u || (rest == 0x1000u && (m & 1))) {
      if (++m == 0x400u) m = 0, ++e;
    }
    h = (e << 10) | m;
  } else {  // subnormal half, or zero
    const float scaled = std::nearbyint(std::fabs(x) * 16777216.0f);  // 2^24
    h = static_cast<uint32_t>(scaled);
  }
  // back to float32
  float y;
  if ((h & 0x7c00u) == 0x7c00u) {
    const uint32_t f = sign | 0x7f800000u | ((h & 0x3ffu) << 13);
    std::memcpy(&y, &f, 4);
    return y;
  }
  if ((h & 0x7c00u) == 0) {
    y = static_cast<float>(h) / 16777216.0f;
  } else {
    const uint32_t f = sign | ((((h >> 10) & 0x1fu) - 15 + 127) << 23) |
                       ((h & 0x3ffu) << 13);
    std::memcpy(&y, &f, 4);
    return y;
  }
  return sign ? -y : y;
}

float HalfToFloat(uint16_t h) {
  const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
  const uint32_t e = (h >> 10) & 0x1fu, m = h & 0x3ffu;
  float y;
  if (e == 0) {
    y = static_cast<float>(m) / 16777216.0f;
    return sign ? -y : y;
  }
  const uint32_t f =
      e == 0x1fu ? sign | 0x7f800000u | (m << 13) : sign | ((e - 15 + 127) << 23) | (m << 13);
  std::memcpy(&y, &f, 4);
  return y;
}

}  // namespace

bool Shape::Valid() const {
  return (heads == 8 || heads == 12 || heads == 16) && columns >= 1 && columns <= 8 &&
         heads % columns == 0 && heads / columns <= 4 && d == 64 * heads && d % kTileInputs == 0 &&
         ff == 4 * d && layers > 0 && vocab > 0 && vocab <= kPaddedVocab &&
         kPaddedVocab % (2 * Step()) == 0;
}

std::vector<std::vector<int>> Shape::Lanes() const {
  switch (CoresPerColumn()) {
    case 1:
      return {{0}};
    case 2:
      return {{0}, {1}};
    case 3:
      return {{0, 1}, {2}};
    default:
      return {{0, 1}, {2, 3}};
  }
}

int Shape::SegmentTiles(int seg) const {
  const int part1 = 1 + 12 * Kt();                    // parameters, q k v
  const int part3 = 4 * Kt() + 16 * Kt() + 4 * Kf();  // out, up, down
  const int final = 1 + kPaddedVocab / Step() * Kt();
  if (seg < 0) return part1;
  return part3 + (seg < layers - 1 ? part1 : final);
}

size_t Shape::BlobBytes() const {
  size_t lane_tiles = 0;  // per core
  for (int seg = -1; seg < layers; ++seg) lane_tiles += SegmentTiles(seg);
  // all cores: columns x cores per column
  return lane_tiles * columns * CoresPerColumn() * kTileBytes;
}

Q8Matrix QuantizeQ8(const float* w, int rows, int cols) {
  Q8Matrix m;
  m.rows = rows;
  m.cols = cols;
  m.q.resize(static_cast<size_t>(rows) * cols);
  m.scale.resize(static_cast<size_t>(rows) * (cols / kBlock));
  for (size_t b = 0; b < m.scale.size(); ++b) {
    const float* x = w + b * kBlock;
    float amax = 0;
    for (int i = 0; i < kBlock; ++i) amax = std::max(amax, std::fabs(x[i]));
    const float d = RoundToHalf(amax / 127.0f);
    const float inv = d > 0 ? 1.0f / d : 0.0f;
    m.scale[b] = d;
    for (int i = 0; i < kBlock; ++i) {
      const float r = std::nearbyint(x[i] * inv);
      m.q[b * kBlock + i] = static_cast<int8_t>(std::clamp(r, -127.0f, 127.0f));
    }
  }
  return m;
}

Q8Matrix FromQ8Blocks(const uint8_t* blocks, int rows, int cols) {
  Q8Matrix m;
  m.rows = rows;
  m.cols = cols;
  const size_t n = static_cast<size_t>(rows) * (cols / kBlock);
  m.q.resize(n * kBlock);
  m.scale.resize(n);
  for (size_t b = 0; b < n; ++b) {
    const uint8_t* p = blocks + b * (2 + kBlock);
    uint16_t h;
    std::memcpy(&h, p, 2);
    m.scale[b] = HalfToFloat(h);
    std::memcpy(&m.q[b * kBlock], p + 2, kBlock);
  }
  return m;
}

void PackTile(const Q8Matrix& m, const int* row, int kt, uint8_t* out) {
  // [block 8][row group 2][half 2][input 16][row 8] int8, then the scales
  // [block 8][row 16] (zenz_kernels.h). Rows past m.rows are zero.
  const int bpr = m.cols / kBlock;
  for (int b = 0; b < 8; ++b)
    for (int rg = 0; rg < 2; ++rg)
      for (int hh = 0; hh < 2; ++hh)
        for (int k = 0; k < 16; ++k)
          for (int n = 0; n < 8; ++n) {
            const int r = row[rg * 8 + n];
            const int c = kt * kTileInputs + b * 32 + hh * 16 + k;
            *out++ = r < m.rows ? static_cast<uint8_t>(m.q[static_cast<size_t>(r) * m.cols + c]) : 0;
          }
  for (int b = 0; b < 8; ++b)
    for (int i = 0; i < kTileRows; ++i) {
      const int r = row[i];
      const float s = r < m.rows ? m.scale[static_cast<size_t>(r) * bpr + kt * 8 + b] : 0.0f;
      std::memcpy(out, &s, 4);
      out += 4;
    }
}

bool Pack(const Shape& shape, const Source& source, uint8_t* blob, float* embed,
          std::string* error) {
  if (!shape.Valid()) {
    *error = "unsupported model shape";
    return false;
  }
  const int d = shape.d, H = shape.heads, L = shape.layers;
  const int kt = shape.Kt(), kf = shape.Kf();
  // Missing tensors are reported once, by name.
  std::string missing;
  auto mat = [&](const std::string& name) -> const Q8Matrix* {
    const Q8Matrix* m = source.matrix(name);
    if (!m && missing.empty()) missing = name;
    return m;
  };
  auto fl = [&](const std::string& name) -> const float* {
    const float* f = source.floats(name);
    if (!f && missing.empty()) missing = name;
    return f;
  };
  // Rows of core j: step s (32 H rows), group g (16).
  auto block_rows = [&](int j, int s, int g, int* out) {
    const int r0 = s * 32 * H + 32 * j + 16 * g;
    for (int i = 0; i < 16; ++i) out[i] = r0 + i;
  };
  // The core's 64 rows of the embedding (its 2 steps' rows).
  auto own = [&](int j, int i) { return (i / 32) * 32 * H + 32 * j + i % 32; };

  // The tiles of core j in segment seg, written from `out` on, each
  // TILE bytes apart by `stride` (the lane's other cores interleave).
  auto core_tiles = [&](int j, int seg, uint8_t* out, size_t stride) -> bool {
    int rows[16];
    auto params = [&](int l) {  // a float tile
      std::vector<float> p(kTileFloats, 0.0f);
      size_t n = 0;
      auto put = [&](const float* src, auto index, int count) {
        for (int i = 0; i < count; ++i) p[n++] = src ? src[index(i)] : 0.0f;
      };
      if (l < L) {
        const std::string b = "blk." + std::to_string(l) + ".";
        const float* bq = fl(b + "attn_qkv.bias");
        for (int part = 0; part < 3; ++part) put(bq, [&](int i) { return part * d + j * 64 + i; }, 64);
        auto steps = [&](int i) { return (i / 32) * 32 * H + 32 * j + i % 32; };
        put(fl(b + "attn_output.bias"), steps, 64);
        put(fl(b + "ffn_up.bias"), steps, 256);
        put(fl(b + "ffn_down.bias"), steps, 64);
        for (const char* n2 : {"attn_norm.weight", "attn_norm.bias", "ffn_norm.weight", "ffn_norm.bias"}) {
          put(fl(b + n2), [&](int i) { return own(j, i); }, 64);
        }
      } else {
        n = 576;
        put(fl("output_norm.weight"), [&](int i) { return own(j, i); }, 64);
        put(fl("output_norm.bias"), [&](int i) { return own(j, i); }, 64);
      }
      std::memcpy(out, p.data(), kTileBytes);
      out += stride;
    };
    auto tiles = [&](const Q8Matrix* m, int count_kt) {
      for (int t = 0; t < count_kt; ++t) {
        if (m) PackTile(*m, rows, t, out);
        out += stride;
      }
    };
    auto part1 = [&](int l) {
      params(l);
      const Q8Matrix* q = mat("blk." + std::to_string(l) + ".attn_qkv.weight");
      for (int g = 0; g < 12; ++g) {
        const int r0 = (g / 4) * d + j * 64 + (g % 4) * 16;
        for (int i = 0; i < 16; ++i) rows[i] = r0 + i;
        tiles(q, kt);
      }
    };
    auto part3 = [&](int l) {
      const std::string b = "blk." + std::to_string(l) + ".";
      const struct {
        const char* name;
        int steps, kts;
      } parts[] = {{"attn_output", 2, kt}, {"ffn_up", 8, kt}, {"ffn_down", 2, kf}};
      for (const auto& part : parts) {
        const Q8Matrix* m = mat(b + part.name + ".weight");
        for (int s = 0; s < part.steps; ++s)
          for (int g = 0; g < 2; ++g) {
            block_rows(j, s, g, rows);
            tiles(m, part.kts);
          }
      }
    };
    auto final = [&] {
      params(L);
      const Q8Matrix* m = mat("output.weight");
      for (int s = 0; s < kPaddedVocab / shape.Step() / 2; ++s)
        for (int g = 0; g < 2; ++g) {
          block_rows(j, s, g, rows);  // rows past the vocabulary: zero
          tiles(m, kt);
        }
    };
    if (seg < 0) {
      part1(0);
    } else {
      part3(seg);
      if (seg < L - 1) {
        part1(seg + 1);
      } else {
        final();
      }
    }
    return missing.empty();
  };

  // Lanes, column-major: per lane its segments, each segment's tiles
  // interleaved over the lane's cores (tile t of each core in turn).
  // Written segment by segment (a layer's matrices are used together).
  struct Lane {
    int column;
    std::vector<int> cores;
    uint8_t* base;
  };
  std::vector<Lane> lanes;
  size_t lane_bytes_per_core = 0;
  for (int seg = -1; seg < L; ++seg) {
    lane_bytes_per_core += static_cast<size_t>(shape.SegmentTiles(seg)) * kTileBytes;
  }
  uint8_t* base = blob;
  for (int c = 0; c < shape.columns; ++c) {
    for (const auto& cores : shape.Lanes()) {
      lanes.push_back({c, cores, base});
      base += lane_bytes_per_core * cores.size();
    }
  }
  for (int seg = -1; seg < L; ++seg) {
    for (Lane& lane : lanes) {
      const size_t n = lane.cores.size();
      for (size_t i = 0; i < n; ++i) {
        const int j = lane.column * shape.CoresPerColumn() + lane.cores[i];
        if (!core_tiles(j, seg, lane.base + i * kTileBytes, n * kTileBytes)) {
          *error = "missing tensor " + missing;
          return false;
        }
      }
      lane.base += static_cast<size_t>(shape.SegmentTiles(seg)) * n * kTileBytes;
    }
  }
  // Embeddings: token rows, then position rows.
  const float* tok = fl("token_embd.weight");
  const float* pos = fl("position_embd.weight");
  if (!tok || !pos) {
    *error = "missing tensor " + missing;
    return false;
  }
  std::memcpy(embed, tok, static_cast<size_t>(shape.vocab) * d * 4);
  std::memcpy(embed + static_cast<size_t>(shape.vocab) * d, pos, static_cast<size_t>(1024) * d * 4);
  return true;
}

}  // namespace mozc::zenz::npu
