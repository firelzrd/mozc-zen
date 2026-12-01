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

// A fake NPU engine (zenz_npu_api.h) for tests of ZenzModel's NPU paths:
// it reads meta.txt as the real one (ctx, slots, ...), takes the weights,
// and answers every evaluation with flat logits favouring one token, so
// that its results are recognizable; positions beyond ctx fail as the real
// engine's do. fake_npu_evals() counts the evaluations.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "zenz/zenz_npu_api.h"

struct ZenzNpu {
  std::map<std::string, long long> meta;
  int vocab = 0, ctx = 0, slots = 0, nb = 4;
  std::vector<unsigned char> weights;
  std::vector<float> embed;
};

namespace {
int g_evals = 0;
}  // namespace

#define EXPORT __attribute__((visibility("default")))

extern "C" {

EXPORT int fake_npu_evals(void) { return g_evals; }

EXPORT int zenz_npu_api_version(void) { return ZENZ_NPU_API_VERSION; }

EXPORT ZenzNpu* zenz_npu_open(const char* dir, char* err, size_t err_size) {
  auto* npu = new ZenzNpu;
  std::ifstream f(std::string(dir) + "/meta.txt");
  std::string k;
  long long v;
  while (f >> k >> v) npu->meta[k] = v;
  npu->vocab = npu->meta["vocab"];
  npu->ctx = npu->meta["ctx"];
  npu->slots = npu->meta["slots"];
  if (!npu->vocab || !npu->ctx || !npu->slots) {
    std::snprintf(err, err_size, "fake: bad meta.txt");
    delete npu;
    return nullptr;
  }
  npu->weights.resize(npu->meta["weights_bytes"]);
  npu->embed.resize((npu->vocab + 1024) * npu->meta["d"]);
  return npu;
}

EXPORT void zenz_npu_close(ZenzNpu* npu) { delete npu; }
EXPORT void* zenz_npu_weights(ZenzNpu* npu, size_t* bytes) {
  *bytes = npu->weights.size();
  return npu->weights.data();
}
EXPORT float* zenz_npu_embeddings(ZenzNpu* npu, size_t* floats) {
  *floats = npu->embed.size();
  return npu->embed.data();
}
EXPORT int zenz_npu_load(ZenzNpu*) { return 0; }
EXPORT int zenz_npu_n_vocab(const ZenzNpu* npu) { return npu->vocab; }
EXPORT int zenz_npu_n_ctx(const ZenzNpu* npu) { return npu->ctx; }
EXPORT int zenz_npu_n_slots(const ZenzNpu* npu) { return npu->slots; }
EXPORT int zenz_npu_n_batch(const ZenzNpu* npu) { return npu->nb; }

static void Logits(const ZenzNpu* npu, float* row) {
  for (int i = 0; i < npu->vocab; ++i) row[i] = 0.0f;
  row[npu->meta.at("favoured")] = 10.0f;
}

EXPORT int zenz_npu_eval(ZenzNpu* npu, int slot, const int* tokens, int n, int pos,
                         float* logits, int last_only) {
  if (slot < 0 || slot >= npu->slots || pos + n > npu->ctx) return -1;
  ++g_evals;
  for (int i = last_only ? n - 1 : 0; i < n; ++i) {
    Logits(npu, logits + (last_only ? 0 : static_cast<size_t>(i) * npu->vocab));
  }
  return 0;
}

EXPORT int zenz_npu_eval_beams(ZenzNpu* npu, int slot0, const int* tokens, int n, int pos,
                               float* logits) {
  if (slot0 < 0 || slot0 + n > npu->slots || pos >= npu->ctx) return -1;
  ++g_evals;
  for (int i = 0; i < n; ++i) Logits(npu, logits + static_cast<size_t>(i) * npu->vocab);
  return 0;
}

EXPORT void zenz_npu_copy(ZenzNpu*, int, int, int, int) {}

}  // extern "C"
