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

#ifndef MOZC_ZENZ_NPU_WEIGHTS_H_
#define MOZC_ZENZ_NPU_WEIGHTS_H_

#include <cstdint>
#include <string>

#include "zenz/npu_pack.h"

namespace mozc::zenz::npu {

// The NPU engine's weights packed from a GGUF file (npu_pack.h): the
// shape from its metadata; tensors read (and dequantized with ggml) as
// they are packed, a layer at a time.
// Returns false (and *error) if the file cannot be read or the model has
// another architecture or shape than the engine's designs support.
// ReadShape sets the model's part of *shape (its columns are the design's,
// as the caller set them).
bool ReadShape(const std::string& gguf_path, Shape* shape, std::string* error);
bool PackFromGguf(const std::string& gguf_path, const Shape& shape,
                  uint8_t* blob, float* embed, std::string* error);

}  // namespace mozc::zenz::npu

#endif  // MOZC_ZENZ_NPU_WEIGHTS_H_
