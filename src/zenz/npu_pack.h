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

#ifndef MOZC_ZENZ_NPU_PACK_H_
#define MOZC_ZENZ_NPU_PACK_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mozc::zenz::npu {

// The weights of the NPU engine (an AMD XDNA NPU; see zenz_npu_api.h), as
// its design reads them: every matrix in q8_0 (rows of 32-input blocks, an
// int8 value each and a scale a block) in GEMV tiles of 16 rows x 256
// inputs, streamed by the weight lanes of the array in the order its cores
// consume them; and the embeddings (token, position) as float32.
//
// A q8_0 model's matrices are its own blocks (int8 and fp16 scales,
// unchanged); other types are dequantized and quantized to q8_0.

// GEMV tile: 16 rows x 256 int8 inputs, then 8 x 16 float scales.
inline constexpr int kTileRows = 16;
inline constexpr int kTileInputs = 256;
inline constexpr size_t kTileBytes = kTileRows * kTileInputs + 8 * kTileRows * 4;
inline constexpr size_t kTileFloats = kTileBytes / 4;
// The vocabulary rows of the LM head, padded (a multiple of 16 H rows for
// H = 8, 12 and 16 heads).
inline constexpr int kPaddedVocab = 6144;

// A GPT-2 model's shape (the engine's design has one per shape), and the
// array columns the design uses (4 on XDNA1; XDNA2 designs may use up to 8).
struct Shape {
  int layers = 0;
  int d = 0;       // embedding width, 64 per head
  int ff = 0;      // feed-forward width
  int heads = 0;
  int vocab = 0;
  int columns = 4;

  bool Valid() const;
  int CoresPerColumn() const { return heads / columns; }
  int Kt() const { return d / kTileInputs; }   // input tiles of d
  int Kf() const { return ff / kTileInputs; }  // input tiles of ff
  int Step() const { return heads * 16; }      // rows of a GEMV step
  // The weight lanes of a column (one or two), as its cores (chain
  // positions).
  std::vector<std::vector<int>> Lanes() const;
  // Tiles a core streams in weight segment seg (-1: the first layer's
  // first part; l: layer l's rest, the next layer's first part or the
  // final norm and LM head).
  int SegmentTiles(int seg) const;
  // Bytes of the weight blob.
  size_t BlobBytes() const;
  // Floats of the embeddings (token rows, then 1024 position rows).
  size_t EmbedFloats() const { return static_cast<size_t>(vocab + 1024) * d; }
};

// A matrix in q8_0: rows x cols int8 values, cols / 32 scales a row.
struct Q8Matrix {
  int rows = 0;
  int cols = 0;
  std::vector<int8_t> q;
  std::vector<float> scale;
};

// q8_0 of float rows: scale = fp16(max |w| / 127), q = round(w / scale)
// (to nearest even), as the reference packer (zenz_npu.py) does.
Q8Matrix QuantizeQ8(const float* w, int rows, int cols);
// A GGUF Q8_0 tensor's blocks (fp16 scale, then 32 int8), unchanged.
Q8Matrix FromQ8Blocks(const uint8_t* blocks, int rows, int cols);

// One GEMV tile of rows row[0..15] and input tile kt of m.
void PackTile(const Q8Matrix& m, const int* row, int kt, uint8_t* out);

// The model's tensors, by GGUF name.
struct Source {
  // A matrix (blk.N.attn_qkv / attn_output / ffn_up / ffn_down, output;
  // output falls back to token_embd); null if missing.
  std::function<const Q8Matrix*(const std::string& name)> matrix;
  // A float tensor (biases, norms, embeddings); null if missing.
  std::function<const float*(const std::string& name)> floats;
};

// Writes the weight blob (shape.BlobBytes()) and the embeddings
// (shape.EmbedFloats()); false (and *error) if a tensor is missing.
bool Pack(const Shape& shape, const Source& source, uint8_t* blob,
          float* embed, std::string* error);

}  // namespace mozc::zenz::npu

#endif  // MOZC_ZENZ_NPU_PACK_H_
