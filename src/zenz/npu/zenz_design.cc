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
// Entry points of the fused zenz decoder's cores (zenz_npu.py): the kernels
// of zenz_kernels.h on the core's arena, a float buffer holding its state.
// Compiled per model with ZK_D (embedding), ZK_FF (feed-forward), ZK_H
// (heads = cores), ZK_CPC (cores per column) and ZK_NB (tokens a pass).
//
// A pass runs n <= ZK_NB tokens ("elements"): either n positions of one
// sequence (a prompt chunk; causal attention within it), or n sequences
// one position each (beams, one cache slot each). GEMVs run all elements
// on one weight tile: W = 4 vectors for ZK_NB <= 4 (aie::mmul<4, 8, 8>),
// else 8 (aie::mmul<8, 8, 8>, AIE2P only); activations [K / 8][W][8].
//
// Ownership: core j owns runs of 32 rows: 64 rows of the embedding (rows
// s R + 32 j + r, s < 2, r < 32, R = 32 H: the rows its GEMVs produce),
// 256 of the feed-forward width (s < 8) and head j. It keeps the residual
// stream of its rows only, normalizes and quantizes them itself (layer
// norm statistics are combined over all cores in one gathered step) and
// broadcasts them as int8 in blocks of 32 (a run) with their scales.
// Takers put each run at its place in the GEMV input, so the weights keep
// their order: a q8_0 GGUF's blocks are streamed as they are.
#include "zenz_kernels.h"

#ifndef ZD_HOT
#define ZD_HOT 0  // 1: the hot kernels only (built at -O2), 0: the rest (-Oz)
#endif
// Profiling switches (-D): ZD_NOGEMV, ZD_NOATT, ZD_NOEMTK (the gathered
// objects' emission and taking) make that part of the work a no-op (wrong
// results, same data movement).

#ifndef ZK_D
#error "ZK_D, ZK_FF, ZK_H, ZK_CPC, ZK_NB, ZK_L, ZK_NXT, ZK_NHS must be defined"
#endif
#define ZK_KT (ZK_D / 256)
#define ZK_KF (ZK_FF / 256)
#ifndef ZK_NB
#define ZK_NB 4
#endif
static_assert(ZK_NB >= 1 && ZK_NB <= 8, "the batch GEMV takes up to 8 vectors");
#define ZK_W (ZK_NB > 4 ? 8 : 4)  // vectors of the batch GEMV
#if ZK_NB > 4 && __AIE_ARCH__ == 20
#error "more than 4 tokens a pass need AIE2P's aie::mmul<8, 8, 8>"
#endif
#define ZK_SCN (ZK_W / 4)  // scale objects of the up projection's round
static_assert(ZK_D == 64 * ZK_H && ZK_FF == 256 * ZK_H, "64 / 256 rows a core");

// Arena layout (floats); zenz_npu.py's A_SIZE mirrors it.
#define A_X 0                               // own rows of x [NB][64]
#define A_QH (A_X + ZK_NB * 64)             // qh int8 [ff / 8][W][8]
// GEMV accumulator groups: the 12 of q, k, v (4 vectors); with 8 vectors
// (data memory) 2, each q, k, v group finished as it completes
#define ZK_ACCG (ZK_W == 8 ? 2 : 12)
#define A_ACC (A_QH + ZK_FF * ZK_W / 4)     // GEMV accumulators [ACCG][2][W][8]
#define A_BIAS (A_ACC + ZK_ACCG * 16 * ZK_W)                // biases (576), LN1 / final, LN2 (128 each)
#define A_QKV (A_BIAS + 832)                // q, k, v of the head [NB][192]
#define A_AST (A_QKV + ZK_NB * 192)         // attention states [NB][160]
#define A_AOUT (A_AST + ZK_NB * 160)        // attention outputs [NB][64]
#define A_ZERO (A_AOUT + ZK_NB * 64)        // zeros (16)
#define A_ST (A_ZERO + 16)                  // layer norm mean, rstd [NB][2]
#define A_SC (A_ST + 16)                    // own block scales [8][W]
#define A_SA (A_SC + 8 * ZK_W)              // sa [d / 32][W]
#define A_SH (A_SA + ZK_D * ZK_W / 32)      // sh [ff / 32][W]
#define A_QA (A_SH + ZK_FF * ZK_W / 32)     // qa int8 [d / 8][W][8]
// (the up projection's outputs [NB][256] are kept in qh's place: the up
// projection runs between the down projection's use of qh and the round
// refilling it, whose first emission quantizes them)
#define A_HL A_QH
static_assert(ZK_FF * ZK_W / 4 >= ZK_NB * 256, "the up projection's outputs fit qh");
// (own normalized rows [NB][64] in the attention outputs' place: each is
// quantized right after it is computed)
#define A_LN A_AOUT
#define A_Q8 (A_QA + ZK_D * ZK_W / 4)      // own int8 rows [NB][256 bytes]
#define A_PS (A_Q8 + ZK_NB * 64)            // the phase's state (int32, 16)
// Unused, one gathered object: the object-sized area just below the
// first buffer of the broadcast's consumer FIFO (allocated right after the
// arena) is overwritten while the FIFO runs (observed with aiecc 1.4.5
// --dynamic-objFifos; it corrupted this arena's tail).
#define A_GUARD (A_PS + 16)
#define A_SIZE (A_GUARD + STEP)

#define BIAS_O 192
#define BIAS_FC 256
#define BIAS_PROJ 512
#define P_LN1 576  // layer norm gamma [64], beta [64] (LN1, or the final)
#define P_LN2 704
#define ZK_P 32           // floats of a core's piece of a gathered object
#define STEP (ZK_H * ZK_P)  // floats of one gathered object

// Round codes (gathered objects every core emits and takes):
#define R_LNS 0  // layer norm statistics: 1 object
#define R_LN1 1  // LN1 / final norm: (n + 1) / 2 int8 objects + 1 scale object
#define R_LN2 2  // LN2: likewise
#define R_A 3    // keys / values (2 n, bfloat16), attention outputs (like LN1)
#define R_C 4    // up projection outputs (2 n int8 + ZK_SCN scale objects)
#define R_LM 5   // LM head, two steps a phase (one object an element)
// A core's scales in a scale object are in the batch activations' order:
// [block 2][element W] (blocks 2 j, 2 j + 1), for the up projection
// [block 8][element W] in ZK_SCN objects of 8 / ZK_SCN blocks.

// Phase kinds (tiles they take) and the phase state's fields.
enum { K_NONE, K_PRM, K_QKV, K_LOC, K_LM };
enum { S_KIND, S_CODE, S_NK, S_WIDE, S_KT, S_STEP, S_G, S_TI, S_NX, S_NKV };

typedef float arena_t[A_SIZE];
typedef int8_t tile_t[ZK_TILE];
#define ZK_WOBJ (ZK_Q4 ? 2 : 1)  // weight tiles an object
typedef float bc_t[STEP];
typedef float chain_t[ZK_CPC * ZK_P];

static inline int8_t *qa(float *ar) { return (int8_t *)(ar + A_QA); }
static inline int8_t *qh(float *ar) { return (int8_t *)(ar + A_QH); }
static inline int8_t *q8(float *ar) { return (int8_t *)(ar + A_Q8); }

namespace {

// Quantizes nblk 32-float blocks b0 .. of h (nblk <= 16; 2^lb blocks an
// element) to int8 q (contiguous) and scales s [block of the element][W]
// (the order of the scale objects); one vector reciprocal for all.
__attribute__((noinline)) void quant_blocks(const float *__restrict h, int nblk, int8_t *__restrict q,
                                            float *__restrict s, int b0, int lb) {
  h += 32 * b0;
  q += 32 * b0;
  aie::set_rounding(aie::rounding_mode::conv_even);
  alignas(64) float am[16];
  aie::store_v(am, splat(1.0f));
  for (int i = 0; i < nblk; i++)
    am[i] = aie::reduce_max(aie::max(absv(aie::load_v<16>(h + 32 * i)), absv(aie::load_v<16>(h + 32 * i + 16))));
  v16f a = aie::load_v<16>(am);
  auto zero = aie::eq(a.cast_to<int32_t>(), aie::broadcast<int32_t, 16>(0));
  v16f inv = aie::select(mulv(recip(aie::select(a, splat(1.0f), zero)), splat(127.0f)), splat(0.0f), zero);
  v16f sc = mulv(a, splat(1.0f / 127.0f));
  for (int i = 0; i < nblk; i++) {
    const float *hb = h + 32 * i;
    const float iv = inv[i];
    aie::vector<int32_t, 16> qa = aie::to_fixed<int32_t>(mulv(aie::load_v<16>(hb), iv), 0);
    aie::vector<int32_t, 16> qb = aie::to_fixed<int32_t>(mulv(aie::load_v<16>(hb + 16), iv), 0);
    aie::accum<acc32, 32> acc;
    acc.from_vector(aie::concat(qa, qb), 0);
    aie::store_v(q + 32 * i, acc.to_vector<int8_t>(0));
    const int b = b0 + i;
    s[ZK_W * (b & ((1 << lb) - 1)) + (b >> lb)] = sc[i];
  }
}

// Runs of a gathered object to their places: nr runs of 2 np words a
// core from word o of its piece. Core j's run s is block s H + j of the
// GEMV input (s0 + s for the later runs of the up projection; attention
// outputs, head-major: 2 j + s); its pairs of words go to dst + U block +
// ds g. Int8 runs (np 4) go into a batch activation ([K / 8][W][8]: U 8 W,
// ds 2 W), scales (np W / 2: [run][element W]) into [block][W] (U W, ds 2).
void take(const float *b, int o, int nr, int32_t *dst, int s0, int head, int np, int ds, int U) {
  for (int j = 0; j < ZK_H; j++)
    for (int s = 0; s < nr; s++) {
      const int32_t *src = (const int32_t *)b + ZK_P * j + o + 2 * np * s;
      int32_t *d = dst + U * (head ? 2 * j + s : (s0 + s) * ZK_H + j);
      for (int g = 0; g < np; g++) d[ds * g] = src[2 * g], d[ds * g + 1] = src[2 * g + 1];
    }
}
#define TAKE_RUNS(b, o, nr, q, e, s0, head) \
  take(b, (o) / 4, nr, (int32_t *)(q) + 2 * (e), s0, head, 4, 2 * ZK_W, 8 * ZK_W)
#define TAKE_SCALES(b, nr, s, s0, head) take(b, 0, nr, (int32_t *)(s), s0, head, ZK_W / 2, 2, ZK_W)
#ifdef ZD_TAKEV
// Vector versions (ZD_TAKEV). The two int8 runs of elements e0 = 2 a and
// e0 + 1 a core has in an object (64 bytes each): per run, the 8-byte
// pieces g of the two elements side by side, 16 bytes at q + U block + ds g
// + 2 e0 words (e0 + 1 past the batch: garbage in an unused column).
void take_pair(const float *b, int32_t *q, int head) {
  for (int j = 0; j < ZK_H; j++)
    for (int s = 0; s < 2; s++) {
      const int32_t *src = (const int32_t *)b + ZK_P * j + 8 * s;
      const auto z = aie::interleave_zip(aie::load_v<8>(src), aie::load_v<8>(src + 16), 2);
      int32_t *d = q + 8 * ZK_W * (head ? 2 * j + s : s * ZK_H + j);
      aie::store_v(d, z.first.extract<4>(0));
      aie::store_v(d + 2 * ZK_W, z.first.extract<4>(1));
      aie::store_v(d + 4 * ZK_W, z.second.extract<4>(0));
      aie::store_v(d + 6 * ZK_W, z.second.extract<4>(1));
    }
}
// Scales: run s of core j (W floats) to block (s0 + s) H + j (or 2 j + s).
void take_sc(const float *b, int nr, float *dst, int s0, int head) {
  for (int j = 0; j < ZK_H; j++)
    for (int s = 0; s < nr; s++)
      aie::store_v(dst + ZK_W * (head ? 2 * j + s : (s0 + s) * ZK_H + j),
                   aie::load_v<ZK_W>(b + ZK_P * j + ZK_W * s));
}
#undef TAKE_SCALES
#define TAKE_SCALES(b, nr, s, s0, head) take_sc(b, nr, s, s0, head)
#endif

// 16 rows of element e of GEMV accumulator group g.
inline v16f acc_rows(const float *ar, int g, int e) {
  const float *a = ar + A_ACC + 16 * ZK_W * g + 8 * e;
  return aie::concat(aie::load_v<8>(a), aie::load_v<8>(a + 8 * ZK_W));
}

}  // namespace

extern "C" {

#if !ZD_HOT
// (Unused elements' columns of the batch activations hold garbage: the
// GEMV's columns are independent, and their outputs are not emitted.)
void zd_init(arena_t ar) { zk_zero(ar + A_ZERO, 16); }

// A layer's parameter tile: biases, the layer norms' gamma / beta.
static void zd_prm(const tile_t t, arena_t ar) { zk_copy((const float *)t, ar, 0, A_BIAS, 832); }

// Object o of round r (n elements) of this core (k: its place in the
// column's chain) into chain[ZK_P k ..). Pieces: int8 rows of elements 2 i
// and 2 i + 1 (64 bytes each), keys / values in halves (bfloat16), the up
// projection's outputs in halves (2 x 64 bytes), the LM head's two steps.
void zd_em(arena_t ar, chain_t c, int32_t k, int32_t r, int32_t o, int32_t n) {
#ifdef ZD_NOEMTK
  return;
#endif
  float *dst = c + ZK_P * k;
  if (r == R_LNS) {
    // per element: the sum and the sum of squares of the rows
    alignas(64) float st[ZK_P];
    aie::store_v(st, splat(0.0f));
    aie::store_v(st + 16, splat(0.0f));
    for (int e = 0; e < n; e++) {
      a16f sx, sq;
      sx.from_vector(splat(0.0f));
      sq.from_vector(splat(0.0f));
      for (int i = 0; i < 64; i += 16) {
        v16f x = aie::load_v<16>(ar + A_X + 64 * e + i);
        sx = aie::add(sx, x);
        sq = aie::mac(sq, x, x);
      }
      st[2 * e] = aie::reduce_add(sx.to_vector<float>());
      st[2 * e + 1] = aie::reduce_add(sq.to_vector<float>());
    }
    zk_copy(st, dst, 0, 0, ZK_P);
    return;
  }
  if (r == R_LM) {  // element o's rows of the phase's two steps
    aie::store_v(dst, acc_rows(ar, 0, o));
    aie::store_v(dst + 16, acc_rows(ar, 1, o));
    return;
  }
  const float *src;
  if (r == R_LN1 || r == R_LN2) {
    if (o == 0) {
      const float *gb = ar + A_BIAS + (r == R_LN1 ? P_LN1 : P_LN2);
      for (int e = 0; e < n; e++) {
        const v16f mv = splat(ar[A_ST + 2 * e]), rv = splat(ar[A_ST + 2 * e + 1]);
        for (int i = 0; i < 64; i += 16) {
          v16f t = mulv(subv(aie::load_v<16>(ar + A_X + 64 * e + i), mv), rv);
          a16f y;
          y.from_vector(aie::load_v<16>(gb + 64 + i));
          aie::store_v(ar + A_LN + 64 * e + i, aie::mac(y, t, aie::load_v<16>(gb + i)).to_vector<float>());
        }
      }
      quant_blocks(ar + A_LN, 2 * n, q8(ar), ar + A_SC, 0, 1);
    }
    src = o < (n + 1) / 2 ? (const float *)(q8(ar) + 128 * o) : ar + A_SC;
  } else if (r == R_A) {
    if (o < 2 * n) {  // element o / 2's key (o even) or value, bfloat16
      src = ar + A_QKV + 192 * (o / 2) + 64 + 32 * (o % 2);
    } else {
      const int a = o - 2 * n;
      if (a == 0) {  // the attention outputs, once
        for (int e = 0; e < n; e++) zk_attn_out(ar + A_AST + 160 * e, ar + A_AOUT + 64 * e, 0);
        quant_blocks(ar + A_AOUT, 2 * n, q8(ar), ar + A_SC, 0, 1);
      }
      src = a < (n + 1) / 2 ? (const float *)(q8(ar) + 128 * a) : ar + A_SC;
    }
  } else {  // R_C: objects 2 e + h (quarters 2 h, 2 h + 1), then the scales
    if (o == 0)
      for (int b = 0; b < 8 * n; b += 16)
        quant_blocks(ar + A_HL, 8 * n - b < 16 ? 8 * n - b : 16, q8(ar), ar + A_SC, b, 3);
    src = o < 2 * n ? (const float *)(q8(ar) + 128 * o) : ar + A_SC + (ZK_SCN > 1 ? 32 * (o - 2 * n) : 0);
  }
  zk_copy(src, dst, 0, 0, ZK_P);
}

// The plan of phase phi of layer l (l == ZK_L: the final norm and LM head)
// for n elements (ng cache reads of nkv tiles): pl[0] tiles it takes,
// pl[1] its round's code (-1: none), pl[2] the round's objects. Phases of
// a layer: 0 parameters, 1 LN statistics, 2 LN1, 3 q k v + attention, 4
// its round, 5 attention projection, 6 statistics, 7 LN2, 8 up projection,
// 9 its round, 10 down projection; after the last layer 0 - 2 (final norm)
// and 3 .. 3 + NHS / 2 - 1, two LM head steps each.
void zd_plan(int32_t *pl, arena_t ar, int32_t phi, int32_t l, int32_t n, int32_t ng, int32_t nkv) {
  // per phase: kind, code (round or local), tiles, objects = a n + b
  static const int8_t kind[12] = {K_PRM, 0, 0, K_QKV, 0, K_LOC, 0, 0, K_LOC, 0, K_LOC, K_LM};
  static const int8_t code[12] = {-1, R_LNS, R_LN1, -1, R_A, R_A, R_LNS, R_LN2, R_C, R_C, R_LNS, R_LM};
  // (weight objects: two 4-bit tiles each, ZK_WOBJ)
  static const int16_t tiles[12] = {1, 0, 0, 12 * ZK_KT / ZK_WOBJ, 0, 4 * ZK_KT / ZK_WOBJ, 0, 0,
                                    16 * ZK_KT / ZK_WOBJ, 0, 4 * ZK_KF / ZK_WOBJ, 2 * ZK_KT / ZK_WOBJ};
  // objects (oa n + ob) / 2: LN rows (n + 1) / 2 + 1 scale object, keys /
  // values 2 n + attention outputs, up projection 2 n + 1, LM head n
  static const int8_t oa[12] = {0, 0, 1, 0, 5, 0, 0, 1, 0, 4, 0, 2};
  static const int8_t ob[12] = {0, 2, 3, 0, 3, 0, 2, 3, 0, 2, 0, 0};
  int32_t *ps = (int32_t *)(ar + A_PS);
  if (l == ZK_L && phi >= 3) phi = 11;
  const int kd = kind[phi], c = code[phi];
  ps[S_KIND] = kd, ps[S_CODE] = c, ps[S_NK] = phi == 10 ? ZK_KF : ZK_KT, ps[S_WIDE] = phi == 10;
  ps[S_KT] = ps[S_STEP] = ps[S_G] = ps[S_TI] = 0;
  ps[S_NX] = l == 0 ? ZK_NXT : 0, ps[S_NKV] = nkv;
  pl[0] = tiles[phi] + (phi == 0 ? ps[S_NX] : 0) + (phi == 3 ? ng * nkv : 0);
  pl[1] = kd == K_LOC ? -1 : c;
  pl[2] = (oa[phi] * n + ob[phi]) / 2 + (phi == 9 ? ZK_SCN - 1 : 0);
}

void zd_gemv(const tile_t t, arena_t ar, int32_t kt, int32_t off, int32_t wide, int32_t n);
#if ZK_ACCG == 2
static void zd_qkv_group(arena_t ar, int32_t g, int32_t n);
#endif
static void zd_qkv_fin(arena_t ar, int32_t n, int32_t ng);
static void zd_attn_tile(const tile_t t, arena_t ar, int32_t h, int32_t ti, int32_t g, int32_t n, int32_t ng);
static void zd_fl(arena_t ar, int32_t r, int32_t s, int32_t n);

// Tile i of the phase (zd_plan).
void zd_tile(const tile_t t, arena_t ar, int32_t i, int32_t n, int32_t ng, int32_t hist) {
  int32_t *ps = (int32_t *)(ar + A_PS);
  const int kind = ps[S_KIND];
  if (kind == K_PRM) {
    if (i < ps[S_NX])  // the input: the core's rows of x [NB][64]
      zk_copy((const float *)t, ar, 0, A_X, ZK_NB * 64);
    else
      zd_prm(t, ar);
    return;
  }
  if (kind == K_QKV && i >= 12 * ZK_KT / ZK_WOBJ) {
    zd_attn_tile(t, ar, hist, ps[S_TI], ps[S_G], n, ng);
    if (++ps[S_TI] == ps[S_NKV]) ps[S_TI] = 0, ps[S_G]++;
    return;
  }
  // the object's weight tiles: K tile S_KT of row group S_G (GEMV steps
  // of a local phase: S_STEP)
#pragma clang loop unroll(disable)
  for (int h = 0; h < ZK_WOBJ; h++) {
    zd_gemv(t + h * ZK_WTILE, ar, ps[S_KT], 16 * ZK_W * (ZK_ACCG == 2 ? ps[S_G] & 1 : ps[S_G]), ps[S_WIDE], n);
    if (++ps[S_KT] == ps[S_NK]) {
      ps[S_KT] = 0;
      if (kind == K_LOC) {  // a step: two row groups
        if (++ps[S_G] == 2) {
          ps[S_G] = 0;
          zd_fl(ar, ps[S_CODE], ps[S_STEP]++, n);
        }
      }
#if ZK_ACCG == 2
      else if (kind == K_QKV) {
        zd_qkv_group(ar, ps[S_G], n);
        if (++ps[S_G] == 12) {
          ps[S_G] = 0;  // (the attention's reads count from 0)
          zd_qkv_fin(ar, n, ng);
        }
      } else {
        ps[S_G]++;
      }
#else
      else if (++ps[S_G] == 12 && kind == K_QKV) {
        ps[S_G] = 0;  // (the attention's reads count from 0)
        zd_qkv_fin(ar, n, ng);
      }
#endif
    }
  }
}

// Takes gathered object o of round r (n elements).
void zd_tk(const bc_t b, arena_t ar, int32_t r, int32_t o, int32_t n) {
#ifdef ZD_NOEMTK
  return;
#endif
  if (r == R_LNS) {
    // each element's mean and variance over all cores: lanes 2 e (sum)
    // and 2 e + 1 (sum of squares) of each core
    a16f t;
    t.from_vector(splat(0.0f));
    for (int j = 0; j < ZK_H; j++) t = aie::add(t, aie::load_v<16>(b + ZK_P * j));
    const v16f mean = mulv(t.to_vector<float>(), splat(1.0f / ZK_D));  // even lanes
    // even lanes: E[x^2] - mean^2
    const v16f rs = rsqrt(addv(subv(aie::shuffle_down(mean, 1), mulv(mean, mean)), splat(1e-5f)));
    // [e][mean, rstd]
    aie::store_v(ar + A_ST, aie::select(mean, aie::shuffle_up(rs, 1), aie::mask<16>::from_uint32(0xaaaa)));
    return;
  }
  if (r == R_LM) return;
  int a = o;  // index among the int8 / scale objects
  if (r == R_A) {
    if (o < 2 * n) return;
    a = o - 2 * n;
  }
  const int head = r == R_A;  // attention outputs: head-major
  if (r != R_C) {
    if (a < (n + 1) / 2) {  // elements 2 a, 2 a + 1
#ifdef ZD_TAKEV
      take_pair(b, (int32_t *)qa(ar) + 4 * a, head);
#else
      TAKE_RUNS(b, 0, 2, qa(ar), 2 * a, 0, head);
      if (2 * a + 1 < n) TAKE_RUNS(b, 64, 2, qa(ar), 2 * a + 1, 0, head);
#endif
    } else {
      TAKE_SCALES(b, 2, ar + A_SA, 0, head);
    }
  } else if (o < 2 * n) {  // element o / 2, runs 4 (o % 2) ..
    TAKE_RUNS(b, 0, 4, qh(ar), o >> 1, 4 * (o & 1), 0);
  } else {  // runs 8 / ZK_SCN (o - 2 n) ..
    TAKE_SCALES(b, 8 / ZK_SCN, ar + A_SH, ZK_SCN > 1 ? 8 / ZK_SCN * (o - 2 * n) : 0, 0);
  }
}

// Step s of a GEMV phase without broadcast (r: R_A for the attention
// projection, R_C the up projection, R_LNS the down projection): bias,
// then the residual into the own rows of x, or GELU into the own h.
static void zd_fl(arena_t ar, int32_t r, int32_t s, int32_t n) {
  for (int e = 0; e < n; e++)
    for (int g = 0; g < 2; g++) {  // the step's 32 rows: acc groups 0, 1
      alignas(64) float a[16];
      aie::store_v(a, acc_rows(ar, g, e));
      const int k = 32 * s + 16 * g;
      float *out = r == R_C ? ar + A_HL + 256 * e + k : ar + A_X + 64 * e + k;  // GELU / residual
      zk_fin(a, ar + A_BIAS, out, out, 0, (r == R_C ? BIAS_FC : r == R_A ? BIAS_O : BIAS_PROJ) + k, 0, 0,
             r == R_C ? 2 : 1);
    }
}

#endif  // !ZD_HOT
#if ZD_HOT
// acc group (off / 16 W) += tile x the elements' activations (qa, or qh if
// wide), K tile kt (the group starts from zero at kt 0).
void zd_gemv(const tile_t t, arena_t ar, int32_t kt, int32_t off, int32_t wide, int32_t n) {
#ifdef ZD_NOGEMV
  return;
#endif
  if (kt == 0) zk_zero(ar + A_ACC + off, 16 * ZK_W);
#if ZK_W == 8
  zk_gemv8(t, wide ? qh(ar) : qa(ar), ar + (wide ? A_SH : A_SA), ar + A_ACC, kt, off, n > 4 ? 2 : 1);
#else
  zk_gemv4(t, wide ? qh(ar) : qa(ar), ar + (wide ? A_SH : A_SA), ar + A_ACC, kt, off);
#endif
}
#else  // !ZD_HOT

// Folds cache tile ti (positions 8 ti ..) into the attention state of the
// elements reading group g: element g when ng > 1 (beams), else all n.
static void zd_attn_tile(const tile_t t, arena_t ar, int32_t h, int32_t ti, int32_t g, int32_t n,
                  int32_t ng) {
#ifdef ZD_NOATT
  return;
#endif
  for (int e = ng > 1 ? g : 0; e < (ng > 1 ? g + 1 : n); e++)
    zk_attn_tile((const bfloat16 *)t, ar + A_AST + 160 * e, h, ti);
}

// Rows 16 g .. of q, k, v of the head of each element = acc group g's rows
// (accumulator g % 2) + biases (2 accumulator groups).
#if ZK_ACCG == 2
static void zd_qkv_group(arena_t ar, int32_t g, int32_t n) {
  for (int e = 0; e < n; e++)
    aie::store_v(ar + A_QKV + 192 * e + 16 * g,
                 addv(acc_rows(ar, g & 1, e), aie::load_v<16>(ar + A_BIAS + 16 * g)));
}
#endif

// (12 accumulator groups: q, k, v of the head of each element = its acc
// rows + biases, then) the attention states from each element's own key /
// value (a prompt chunk's element, ng == 1, also sees the chunk's earlier
// elements).
static void zd_qkv_fin(arena_t ar, int32_t n, int32_t ng) {
  for (int e = 0; e < n; e++) {
    float *qkv = ar + A_QKV + 192 * e, *st = ar + A_AST + 160 * e;
#if ZK_ACCG == 12
    for (int g = 0; g < 12; g++)
      aie::store_v(qkv + 16 * g, addv(acc_rows(ar, g, e), aie::load_v<16>(ar + A_BIAS + 16 * g)));
#endif
    zk_attn_init(qkv, st);  // (k, v then bfloat16, for the cache and the chunk)
    if (ng == 1)
      for (int e2 = 0; e2 < e; e2++) zk_attn_tile((const bfloat16 *)(ar + A_QKV + 192 * e2 + 64), st, 1, 0);
  }
}

// The upper cores' pieces of a chain object.
void zd_chain(const chain_t in, chain_t out, int32_t n) { zk_copy(in, out, 0, 0, n); }

#endif  // !ZD_HOT
}  // extern "C"
