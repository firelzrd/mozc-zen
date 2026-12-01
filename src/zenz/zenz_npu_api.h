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

// C interface of the zenz NPU engine (libzenz_npu.so, built per model shape
// by npu/build_engine.sh), for loading at run time.
//
// The engine runs up to n_batch tokens a pass through the fused decoder on
// the NPU: positions of one sequence (a prompt chunk), or one position of
// several sequences (beams). Each slot is a key/value cache of one sequence
// (positions 0 .. n_ctx - 1).
#ifndef MOZC_ZENZ_ZENZ_NPU_API_H_
#define MOZC_ZENZ_ZENZ_NPU_API_H_

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZENZ_NPU_API_VERSION 3

typedef struct ZenzNpu ZenzNpu;

// ZENZ_NPU_API_VERSION of the library.
int zenz_npu_api_version(void);

// Opens the NPU with the design in dir (final.xclbin, meta.txt). NULL on
// failure, with a message in err. The weights are then written (packed:
// zenz/npu_pack.h) to zenz_npu_weights and zenz_npu_embeddings, and
// zenz_npu_load sends them to the NPU before the first eval.
ZenzNpu* zenz_npu_open(const char* dir, char* err, size_t err_size);
void zenz_npu_close(ZenzNpu* npu);

// The weight blob (*bytes) and the embeddings (*floats: token rows, then
// 1024 position rows), to write.
void* zenz_npu_weights(ZenzNpu* npu, size_t* bytes);
float* zenz_npu_embeddings(ZenzNpu* npu, size_t* floats);
// 0 on success.
int zenz_npu_load(ZenzNpu* npu);

int zenz_npu_n_vocab(const ZenzNpu* npu);
int zenz_npu_n_ctx(const ZenzNpu* npu);
int zenz_npu_n_slots(const ZenzNpu* npu);  // caches (sequences)
int zenz_npu_n_batch(const ZenzNpu* npu);  // tokens one pass runs

// Runs n tokens at positions pos .. pos + n - 1 of the sequence in `slot`
// (whose positions 0 .. pos - 1 are in the cache), in passes of up to
// n_batch tokens; writes n_vocab logits per token to logits (n x n_vocab),
// or only the last token's when last_only. 0 on success.
int zenz_npu_eval(ZenzNpu* npu, int slot, const int* tokens, int n, int pos,
                  float* logits, int last_only);

// Runs one token per sequence for n sequences in slots slot0 .. slot0 + n
// - 1, all at position pos; writes n x n_vocab logits. 0 on success.
int zenz_npu_eval_beams(ZenzNpu* npu, int slot0, const int* tokens, int n,
                        int pos, float* logits);

// Copies the cache entries of positions p0 .. p1 - 1 from slot src to dst.
void zenz_npu_copy(ZenzNpu* npu, int src, int dst, int p0, int p1);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // MOZC_ZENZ_ZENZ_NPU_API_H_
