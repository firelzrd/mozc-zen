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

#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "testing/gunit.h"

namespace mozc::zenz::npu {
namespace {

TEST(NpuPackTest, BlobSizesOfTheShippedShapes) {
  // As the reference packer's weights.bin (zenz-xsmall, -small, -medium).
  EXPECT_EQ((Shape{6, 512, 2048, 8, 6000}).BlobBytes(), 25030656u);
  EXPECT_EQ((Shape{12, 768, 3072, 12, 6000}).BlobBytes(), 101578752u);
  EXPECT_EQ((Shape{24, 1024, 4096, 16, 6000}).BlobBytes(), 348659712u);
  EXPECT_EQ((Shape{6, 512, 2048, 8, 6000}).EmbedFloats() * 4, 14385152u);
}

TEST(NpuPackTest, WiderDesigns) {
  // XDNA2: 8 columns of one core (xsmall), 6 of two (small); blobs of the
  // same size as on 4 columns, laid out per column.
  EXPECT_TRUE((Shape{6, 512, 2048, 8, 6000, 8}).Valid());
  EXPECT_TRUE((Shape{12, 768, 3072, 12, 6000, 6}).Valid());
  EXPECT_FALSE((Shape{12, 768, 3072, 12, 6000, 8}).Valid());  // 12 % 8
  EXPECT_FALSE((Shape{6, 512, 2048, 8, 6000, 1}).Valid());    // 8 cores a column
  EXPECT_EQ((Shape{6, 512, 2048, 8, 6000, 8}).BlobBytes(), 25030656u);
  EXPECT_EQ((Shape{12, 768, 3072, 12, 6000, 6}).BlobBytes(), 101578752u);
  EXPECT_EQ((Shape{6, 512, 2048, 8, 6000, 8}).Lanes().size(), 1u);
}

TEST(NpuPackTest, OnlyTheDesignsShapes) {
  EXPECT_TRUE((Shape{6, 512, 2048, 8, 6000}).Valid());
  EXPECT_FALSE((Shape{6, 256, 1024, 4, 6000}).Valid());   // 4 heads
  EXPECT_FALSE((Shape{6, 512, 1536, 8, 6000}).Valid());   // ff != 4 d
  EXPECT_FALSE((Shape{6, 512, 2048, 8, 7000}).Valid());   // vocabulary
}

TEST(NpuPackTest, QuantizeQ8RoundsToNearestEven) {
  std::vector<float> w(32, 0.0f);
  w[0] = 127.0f;  // scale 1
  w[1] = 0.5f;
  w[2] = 1.5f;
  w[3] = 2.5f;
  w[4] = -2.5f;
  const Q8Matrix m = QuantizeQ8(w.data(), 1, 32);
  ASSERT_EQ(m.scale.size(), 1u);
  EXPECT_EQ(m.scale[0], 1.0f);
  EXPECT_EQ(m.q[0], 127);
  EXPECT_EQ(m.q[1], 0);
  EXPECT_EQ(m.q[2], 2);
  EXPECT_EQ(m.q[3], 2);
  EXPECT_EQ(m.q[4], -2);
}

TEST(NpuPackTest, QuantizeQ8ScalesAreHalves) {
  std::vector<float> w(64);
  for (int i = 0; i < 64; ++i) w[i] = 0.001f * (i + 1) * (i % 2 ? -1 : 1);
  const Q8Matrix m = QuantizeQ8(w.data(), 1, 64);
  for (float s : m.scale) {
    uint32_t u;
    std::memcpy(&u, &s, 4);
    EXPECT_EQ(u & 0x1fffu, 0u) << s;  // 10 mantissa bits
    EXPECT_GT(s, 0.0f);
  }
  // the block's largest value maps to about 127
  EXPECT_NEAR(m.q[63], -127, 1);
}

TEST(NpuPackTest, FromQ8BlocksKeepsTheBlocks) {
  std::vector<uint8_t> block(34);
  const uint16_t half_two = 0x4000;  // 2.0
  std::memcpy(block.data(), &half_two, 2);
  for (int i = 0; i < 32; ++i) block[2 + i] = static_cast<uint8_t>(i - 16);
  const Q8Matrix m = FromQ8Blocks(block.data(), 1, 32);
  EXPECT_EQ(m.scale[0], 2.0f);
  for (int i = 0; i < 32; ++i) EXPECT_EQ(m.q[i], i - 16);
}

TEST(NpuPackTest, PackTileLayout) {
  Q8Matrix m;
  m.rows = 16;
  m.cols = 512;
  m.q.resize(16 * 512);
  m.scale.resize(16 * 16);
  for (int r = 0; r < 16; ++r)
    for (int c = 0; c < 512; ++c) m.q[r * 512 + c] = static_cast<int8_t>((r * 7 + c) % 251 - 125);
  for (size_t i = 0; i < m.scale.size(); ++i) m.scale[i] = 0.5f * i;
  int rows[16];
  for (int i = 0; i < 16; ++i) rows[i] = i;
  std::vector<uint8_t> tile(kTileBytes);
  PackTile(m, rows, 1, tile.data());
  for (int b = 0; b < 8; ++b)
    for (int rg = 0; rg < 2; ++rg)
      for (int hh = 0; hh < 2; ++hh)
        for (int k = 0; k < 16; ++k)
          for (int n = 0; n < 8; ++n) {
            const int at = (((b * 2 + rg) * 2 + hh) * 16 + k) * 8 + n;
            const int r = rg * 8 + n, c = 256 + b * 32 + hh * 16 + k;
            ASSERT_EQ(static_cast<int8_t>(tile[at]), m.q[r * 512 + c]);
          }
  for (int b = 0; b < 8; ++b)
    for (int i = 0; i < 16; ++i) {
      float s;
      std::memcpy(&s, &tile[4096 + (b * 16 + i) * 4], 4);
      EXPECT_EQ(s, m.scale[i * 16 + 8 + b]);
    }
  // rows past the matrix are zero
  rows[15] = 16;
  PackTile(m, rows, 0, tile.data());
  float s;
  std::memcpy(&s, &tile[4096 + 15 * 4], 4);
  EXPECT_EQ(s, 0.0f);
}

// A one-layer model of the smallest shape, with recognizable values.
class TinyModel {
 public:
  explicit TinyModel(const Shape& s) : shape_(s) {
    auto mat = [&](const std::string& name, int rows, int cols) {
      std::vector<float> w(static_cast<size_t>(rows) * cols);
      for (size_t i = 0; i < w.size(); ++i) w[i] = 0.01f * static_cast<float>(i % 97) - 0.4f;
      matrices_[name] = QuantizeQ8(w.data(), rows, cols);
    };
    auto vec = [&](const std::string& name, size_t n, float base) {
      std::vector<float> v(n);
      for (size_t i = 0; i < n; ++i) v[i] = base + static_cast<float>(i);
      floats_[name] = v;
    };
    const int d = s.d;
    mat("blk.0.attn_qkv.weight", 3 * d, d);
    mat("blk.0.attn_output.weight", d, d);
    mat("blk.0.ffn_up.weight", s.ff, d);
    mat("blk.0.ffn_down.weight", d, s.ff);
    mat("output.weight", s.vocab, d);
    vec("blk.0.attn_qkv.bias", 3 * d, 1000);
    vec("blk.0.attn_output.bias", d, 2000);
    vec("blk.0.ffn_up.bias", s.ff, 3000);
    vec("blk.0.ffn_down.bias", d, 4000);
    for (const char* n : {"attn_norm.weight", "attn_norm.bias", "ffn_norm.weight", "ffn_norm.bias"}) {
      vec(std::string("blk.0.") + n, d, 5000);
    }
    vec("output_norm.weight", d, 6000);
    vec("output_norm.bias", d, 7000);
    vec("token_embd.weight", static_cast<size_t>(s.vocab) * d, 0);
    vec("position_embd.weight", 1024u * d, 0.5f);
  }

  Source source() {
    Source src;
    src.matrix = [this](const std::string& n) -> const Q8Matrix* {
      auto it = matrices_.find(n);
      return it == matrices_.end() ? nullptr : &it->second;
    };
    src.floats = [this](const std::string& n) -> const float* {
      auto it = floats_.find(n);
      return it == floats_.end() ? nullptr : it->second.data();
    };
    return src;
  }
  std::map<std::string, Q8Matrix> matrices_;
  std::map<std::string, std::vector<float>> floats_;

 private:
  Shape shape_;
};

TEST(NpuPackTest, PackLaysOutLanesAndTiles) {
  const Shape s{1, 512, 2048, 8, 100};
  TinyModel model(s);
  std::vector<uint8_t> blob(s.BlobBytes());
  std::vector<float> embed(s.EmbedFloats());
  std::string error;
  ASSERT_TRUE(Pack(s, model.source(), blob.data(), embed.data(), &error)) << error;
  // Lane 0 of column 0 has core 0 alone: its first tile is the parameter
  // tile of layer 0: the head's q, k, v biases (rows 0.., d.., 2 d..).
  const float* p = reinterpret_cast<const float*>(blob.data());
  EXPECT_EQ(p[0], 1000.0f);
  EXPECT_EQ(p[64], 1000.0f + 512);
  EXPECT_EQ(p[128], 1000.0f + 1024);
  // then the attention output biases of its rows (0 .. 31, then 256 ..)
  EXPECT_EQ(p[192], 2000.0f);
  EXPECT_EQ(p[192 + 32], 2000.0f + 256);
  // its second tile: q rows 0 .. 15, input tile 0
  std::vector<uint8_t> tile(kTileBytes);
  int rows[16];
  for (int i = 0; i < 16; ++i) rows[i] = i;
  PackTile(model.matrices_["blk.0.attn_qkv.weight"], rows, 0, tile.data());
  EXPECT_EQ(std::memcmp(blob.data() + kTileBytes, tile.data(), kTileBytes), 0);
  // embeddings: token rows, then positions
  EXPECT_EQ(embed[5], 5.0f);
  EXPECT_EQ(embed[static_cast<size_t>(s.vocab) * s.d], 0.5f);
}

TEST(NpuPackTest, MissingTensor) {
  const Shape s{1, 512, 2048, 8, 100};
  TinyModel model(s);
  model.matrices_.erase("blk.0.ffn_up.weight");
  std::vector<uint8_t> blob(s.BlobBytes());
  std::vector<float> embed(s.EmbedFloats());
  std::string error;
  EXPECT_FALSE(Pack(s, model.source(), blob.data(), embed.data(), &error));
  EXPECT_EQ(error, "missing tensor blk.0.ffn_up.weight");
}

}  // namespace
}  // namespace mozc::zenz::npu
