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

#include "zenz/npu_weights.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "ggml.h"
#include "gguf.h"

namespace mozc::zenz::npu {
namespace {

// A GGUF file's metadata and its tensors' bytes (read on demand).
class Gguf {
 public:
  ~Gguf() {
    if (gguf_) gguf_free(gguf_);
    if (meta_) ggml_free(meta_);
    if (file_) std::fclose(file_);
  }

  bool Open(const std::string& path, std::string* error) {
    gguf_init_params params = {/*no_alloc=*/true, /*ctx=*/&meta_};
    gguf_ = gguf_init_from_file(path.c_str(), params);
    file_ = std::fopen(path.c_str(), "rb");
    if (!gguf_ || !meta_ || !file_) {
      *error = "cannot read " + path;
      return false;
    }
    return true;
  }

  // A u32 value of the metadata, or -1.
  int64_t U32(const char* key) const {
    const int64_t id = gguf_find_key(gguf_, key);
    return id < 0 ? -1 : gguf_get_val_u32(gguf_, id);
  }

  const ggml_tensor* Tensor(const std::string& name) const {
    return ggml_get_tensor(meta_, name.c_str());
  }

  // The tensor's bytes, as stored.
  bool Read(const std::string& name, std::vector<uint8_t>* out) const {
    const int64_t id = gguf_find_tensor(gguf_, name.c_str());
    const ggml_tensor* t = Tensor(name);
    if (id < 0 || !t) return false;
    out->resize(ggml_nbytes(t));
    const long offset =
        static_cast<long>(gguf_get_data_offset(gguf_) + gguf_get_tensor_offset(gguf_, id));
    return std::fseek(file_, offset, SEEK_SET) == 0 &&
           std::fread(out->data(), 1, out->size(), file_) == out->size();
  }

  // The tensor as float32 (dequantized), row-major.
  bool Floats(const std::string& name, std::vector<float>* out) const {
    const ggml_tensor* t = Tensor(name);
    std::vector<uint8_t> raw;
    if (!t || !Read(name, &raw)) return false;
    out->resize(ggml_nelements(t));
    if (t->type == GGML_TYPE_F32) {
      std::memcpy(out->data(), raw.data(), out->size() * 4);
      return true;
    }
    const ggml_type_traits* traits = ggml_get_type_traits(t->type);
    if (!traits || !traits->to_float) return false;
    traits->to_float(raw.data(), out->data(), out->size());
    return true;
  }

 private:
  gguf_context* gguf_ = nullptr;
  ggml_context* meta_ = nullptr;
  std::FILE* file_ = nullptr;
};

}  // namespace

bool ReadShape(const std::string& gguf_path, Shape* shape, std::string* error) {
  Gguf g;
  if (!g.Open(gguf_path, error)) return false;
  shape->layers = g.U32("gpt2.block_count");
  shape->d = g.U32("gpt2.embedding_length");
  shape->ff = g.U32("gpt2.feed_forward_length");
  shape->heads = g.U32("gpt2.attention.head_count");
  const ggml_tensor* tok = g.Tensor("token_embd.weight");
  shape->vocab = tok ? static_cast<int>(tok->ne[1]) : 0;
  if (!shape->Valid()) {
    *error = "not a GPT-2 model of a shape the NPU engine supports";
    return false;
  }
  return true;
}

bool PackFromGguf(const std::string& gguf_path, const Shape& shape,
                  uint8_t* blob, float* embed, std::string* error) {
  Gguf g;
  if (!g.Open(gguf_path, error)) return false;
  // The matrices of the last layers used (the packer goes a layer at a time).
  std::deque<std::pair<std::string, std::unique_ptr<Q8Matrix>>> matrices;
  std::map<std::string, std::vector<float>> floats;
  Source source;
  source.matrix = [&](const std::string& asked) -> const Q8Matrix* {
    std::string name = asked;
    if (name == "output.weight" && !g.Tensor(name)) name = "token_embd.weight";  // tied
    for (const auto& [n, m] : matrices) {
      if (n == name) return m.get();
    }
    const ggml_tensor* t = g.Tensor(name);
    if (!t || t->ne[0] % 32 != 0) return nullptr;
    const int cols = static_cast<int>(t->ne[0]), rows = static_cast<int>(t->ne[1]);
    auto m = std::make_unique<Q8Matrix>();
    if (t->type == GGML_TYPE_Q8_0) {
      std::vector<uint8_t> raw;
      if (!g.Read(name, &raw)) return nullptr;
      *m = FromQ8Blocks(raw.data(), rows, cols);
    } else {
      std::vector<float> w;
      if (!g.Floats(name, &w)) return nullptr;
      *m = QuantizeQ8(w.data(), rows, cols);
    }
    if (matrices.size() >= 10) matrices.pop_front();
    matrices.emplace_back(name, std::move(m));
    return matrices.back().second.get();
  };
  source.floats = [&](const std::string& name) -> const float* {
    auto it = floats.find(name);
    if (it == floats.end()) {
      std::vector<float> v;
      if (!g.Floats(name, &v)) return nullptr;
      it = floats.emplace(name, std::move(v)).first;
    }
    return it->second.data();
  };
  return Pack(shape, source, blob, embed, error);
}

}  // namespace mozc::zenz::npu
