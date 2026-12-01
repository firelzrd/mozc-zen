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

// AIE2 (NPU1) kernel functions of the fused zenz (GPT-2) decoder: block-scaled int8
// GEMV, layer norm with activation quantization, GELU, attention over the
// key/value cache, and the small copies of the on-chip gather.
//
// Numerics (see zenz_ref.py, which mirrors them in numpy):
// - weights: int8 in 32-element blocks along the input dimension, one float
//   scale per block (a value exact in fp16, as llama.cpp's q8_0);
// - activations: quantized to int8 the same way (32-element blocks, float
//   scale = max|x| / 127, round half to even) before every matrix product;
// - everything else float32: layer norm, residual stream, attention with a
//   float32 key/value cache, GELU (tanh form), logits.
//
// Weight tile (ZK_TILE bytes): 16 output rows x 256 inputs. Bytes 0..4095
// hold aie::mmul<1, 16, 8> B operands, [block 8][row group 2][half 2]
// [16 inputs][8 rows]; then float scales [block 8][row 16].
#ifndef ZENZ_KERNELS_H_
#define ZENZ_KERNELS_H_

#include <stdint.h>

#include <aie_api/aie.hpp>


#define ZK_ROWS 16
#define ZK_K 256
#define ZK_TILE (ZK_ROWS * ZK_K + 8 * ZK_ROWS * 4)
// Positions of a key / value cache tile ([ZK_KP][k 64 | v 64] bfloat16,
// padded to ZK_TILE bytes): 16, a multiple of the 4 positions of a batch.
#define ZK_KP 16

using v16f = aie::vector<float, 16>;
using a16f = aie::accum<accfloat, 16>;

namespace {

inline v16f mulv(v16f a, v16f b) { return aie::mul(a, b).to_vector<float>(); }
#if __AIE_ARCH__ == 20
inline v16f mulv(v16f a, float b) { return aie::mul(a, b).to_vector<float>(); }
#else
// (one emulated float product in the program: memory is short on AIE2P)
inline v16f mulv(v16f a, float b) { return mulv(a, aie::broadcast<float, 16>(b)); }
#endif
inline v16f addv(v16f a, v16f b) { return aie::add(a, b); }
inline v16f subv(v16f a, v16f b) { return aie::sub(a, b); }
inline v16f splat(float a) { return aie::broadcast<float, 16>(a); }

// |a| per lane (aie::abs on float vectors gives wrong results on AIE2 with
// this toolchain): the sign bit cleared.
inline v16f absv(v16f a) {
  return aie::bit_and(a.cast_to<int32_t>(), aie::broadcast<int32_t, 16>(0x7fffffff)).cast_to<float>();
}

// 1 / a per lane (a > 0 normal): bit-trick estimate, then Newton steps
// (relative error 1e-1 -> 1e-2 -> 1e-4 -> 1e-8 -> float rounding).
__attribute__((noinline)) v16f recip(v16f a) {
  v16f y = aie::sub(aie::broadcast<int32_t, 16>(0x7EF311C7), a.cast_to<int32_t>()).cast_to<float>();
  for (int i = 0; i < 3; i++) y = mulv(y, subv(splat(2.0f), mulv(a, y)));
  return y;
}

// 1 / sqrt(a) per lane (a > 0 normal), likewise.
__attribute__((noinline)) v16f rsqrt(v16f a) {
  aie::vector<int32_t, 16> i = a.cast_to<int32_t>();
  v16f y = aie::sub(aie::broadcast<int32_t, 16>(0x5F3759DF),
                    aie::downshift(i, 1)).cast_to<float>();
  v16f h = mulv(a, splat(0.5f));
  for (int k = 0; k < 3; k++) y = mulv(y, subv(splat(1.5f), mulv(h, mulv(y, y))));
  return y;
}

// exp(x) for x <= 88: 2^n 2^f (n = round(x log2 e), |f| <= 1/2) with a
// degree-7 polynomial for 2^f (relative error ~1e-7); far smaller than
// mlir-aie's exp_f32.h.
__attribute__((noinline)) v16f expv(v16f x) {
  // ln(2)^k / k!, k = 7 .. 1
  static const float c[7] = {1.5252734e-5f, 1.5403530e-4f, 1.3333558e-3f, 9.6181291e-3f,
                             5.5504109e-2f, 2.4022651e-1f, 6.9314718e-1f};
  v16f y = mulv(aie::max(x, splat(-87.0f)), 1.44269504f);
  const v16f magic = splat(12582912.0f);  // 1.5 * 2^23: rounds to an integer
  v16f t = addv(y, magic);
  v16f f = subv(y, subv(t, magic));
  v16f p = splat(c[0]);
  for (int i = 1; i < 7; i++) p = addv(mulv(p, f), splat(c[i]));
  p = addv(mulv(p, f), splat(1.0f));
  aie::vector<int32_t, 16> n = aie::sub(t.cast_to<int32_t>(), aie::broadcast<int32_t, 16>(0x4b400000));
  return aie::add(p.cast_to<int32_t>(), aie::upshift(n, 23)).cast_to<float>();
}

// Quantizes blocks of 32 floats h[0 .. 32 nblk) to int8 q with the block
// scales max|x| / 127 (s), 16 blocks at a time so that one vector
// reciprocal serves 16 blocks (float multiplies are emulated on AIE2).
__attribute__((noinline)) void quant_v(const float *__restrict h, int nblk,
                                       int8_t *__restrict q, float *__restrict s) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  alignas(64) float am[16];
  for (int g0 = 0; g0 < nblk; g0 += 16) {
    int n = nblk - g0 < 16 ? nblk - g0 : 16;
    aie::store_v(am, splat(1.0f));
    for (int i = 0; i < n; i++) {
      const float *hb = h + 32 * (g0 + i);
      am[i] = aie::reduce_max(aie::max(absv(aie::load_v<16>(hb)), absv(aie::load_v<16>(hb + 16))));
    }
    v16f a = aie::load_v<16>(am);
    auto zero = aie::eq(a.cast_to<int32_t>(), aie::broadcast<int32_t, 16>(0));
    v16f inv = aie::select(mulv(recip(aie::select(a, splat(1.0f), zero)), splat(127.0f)),
                           splat(0.0f), zero);
    v16f sc = mulv(a, splat(1.0f / 127.0f));
    for (int i = 0; i < n; i++) {
      const float *hb = h + 32 * (g0 + i);
      float iv = inv[i];
      aie::vector<int32_t, 16> qa = aie::to_fixed<int32_t>(mulv(aie::load_v<16>(hb), iv), 0);
      aie::vector<int32_t, 16> qb = aie::to_fixed<int32_t>(mulv(aie::load_v<16>(hb + 16), iv), 0);
      aie::accum<acc32, 32> acc;
      acc.from_vector(aie::concat(qa, qb), 0);
      aie::store_v(q + 32 * (g0 + i), acc.to_vector<int8_t>(0));
      s[g0 + i] = sc[i];
    }
  }
}

}  // namespace

namespace {

void zk_zero(float *__restrict acc, int32_t n) {
  for (int i = 0; i < n; i += 16) aie::store_v(acc + i, splat(0.0f));
}

// acc[off..off+16) += tile x (qa, sa)[kt * 256 ...]. AIE2 only (aie::mmul<1, 16, 8>
// does not exist on AIE2P; the decoder uses zk_gemv4).
#if __AIE_ARCH__ == 20
void zk_gemv(const int8_t *__restrict w, const int8_t *__restrict qa,
             const float *__restrict sa, float *__restrict acc, int32_t kt,
             int32_t off) {
  qa += kt * ZK_K;
  sa += kt * 8;
  const float *__restrict ws = (const float *)(w + ZK_ROWS * ZK_K);
  using MM = aie::mmul<1, 16, 8, int8_t, int8_t>;
  // int -> float exactly for |x| < 2^22: add 1.5 * 2^23's bits, subtract it.
  const aie::vector<int32_t, 16> magic_i = aie::broadcast<int32_t, 16>(0x4B400000);
  const v16f magic_f = splat(12582912.0f);
  a16f sum;
  sum.from_vector(aie::load_v<16>(acc + off));
  // Unrolled by 2 (full unrolling spills the weight vectors to the stack).
#pragma clang loop unroll_count(2)
  for (int b = 0; b < 8; b++) {
    aie::vector<int8_t, 32> a = aie::load_v<32>(qa + 32 * b);
    const int8_t *wb = w + 512 * b;
    MM m0, m1;
    m0.mul(a.extract<16>(0), aie::load_v<128>(wb));
    m1.mul(a.extract<16>(0), aie::load_v<128>(wb + 256));
    m0.mac(a.extract<16>(1), aie::load_v<128>(wb + 128));
    m1.mac(a.extract<16>(1), aie::load_v<128>(wb + 384));
    aie::vector<int32_t, 16> dots = aie::concat(m0.to_vector<int32_t>(), m1.to_vector<int32_t>());
    v16f df = subv(aie::add(dots, magic_i).cast_to<float>(), magic_f);
    v16f sc = mulv(aie::load_v<16>(ws + 16 * b), sa[b]);
    sum = aie::mac(sum, df, sc);
  }
  aie::store_v(acc + off, sum.to_vector<float>());
}
#endif

#ifndef ZK_Q4
#define ZK_Q4 0  // 1: 4-bit weight tiles (zk_wop)
#endif
// Bytes of a weight tile (16 rows x 256 inputs).
#define ZK_WTILE (ZK_Q4 ? ZK_TILE / 2 : ZK_TILE)
#if ZK_Q4
// A 4-bit tile (ZK_TILE / 2 bytes, two a weight object): the B operands'
// 64-byte chunks as 32 bytes each (byte i: chunk byte i in the low nibble,
// byte 32 + i in the high one, signed), then the block scales as bfloat16
// [block 8][row 16].
#define ZK_WS_OFF (ZK_ROWS * ZK_K / 2)
inline aie::vector<int8_t, 64> zk_wop(const int8_t *__restrict w, int chunk) {
  const aie::vector<int8_t, 32> v = aie::load_v<32>(w + 32 * chunk);
  return aie::concat(aie::downshift(aie::upshift(v, 4), 4), aie::downshift(v, 4));
}
// The 16 rows' scales of block b.
inline v16f zk_wsc(const int8_t *__restrict w, int b) {
  aie::accum<accfloat, 16> a;
  a.from_vector(aie::load_v<16>((const bfloat16 *)(w + ZK_WS_OFF) + 16 * b));
  return a.to_vector<float>();
}
#else
// An int8 tile (ZK_TILE bytes): the B operands, then the block scales as
// float [block 8][row 16].
inline aie::vector<int8_t, 64> zk_wop(const int8_t *__restrict w, int chunk) {
  return aie::load_v<64>(w + 64 * chunk);
}
inline v16f zk_wsc(const int8_t *__restrict w, int b) {
  return aie::load_v<16>((const float *)(w + ZK_ROWS * ZK_K) + 16 * b);
}
#endif

// Batch GEMV of W = 4 (aie::mmul<4, 8, 8>, native on AIE2) or W = 8
// (aie::mmul<8, 8, 8>, native on AIE2P) activation vectors, laid out
// [K / 8][W][8] (qa), block scales [K / 32][W] (sa).
// Tile B operands: [block 8][row group 2][k step 4][8 inputs][8 rows]
// (zk_wop chunk 8 block + 4 row group + k step).
// acc: [half 2][W][8 rows] floats at off (rows 0-7, then 8-15; vector v
// at [half][v]).
// The batch GEMV's float32 products (AIE2P emulates them with bfloat16
// products): ZK_FP 0 as aie::mul / aie::mac (the intrinsics' "safe"
// accuracy), 1 "fast", 2 "low" (operands split in two bfloat16, three
// products: relative error about 2^-16).
#ifndef ZK_FP
#define ZK_FP 0
#endif
inline aie::vector<float, 32> zk_mulf(aie::vector<float, 32> a, aie::vector<float, 32> b) {
#if __AIE_ARCH__ == 20 && (ZK_FP == 1 || ZK_FP == 2)
  // AIE2: 16 lanes a product
#if ZK_FP == 1
#define ZK_MUL16 ::mul_elem_16_accuracy_fast
#define ZK_MAC16 ::mac_elem_16_accuracy_fast
#else
#define ZK_MUL16 ::mul_elem_16_accuracy_low
#define ZK_MAC16 ::mac_elem_16_accuracy_low
#endif
  return aie::concat(aie::accum<accfloat, 16>(ZK_MUL16(a.extract<16>(0), b.extract<16>(0))).to_vector<float>(),
                     aie::accum<accfloat, 16>(ZK_MUL16(a.extract<16>(1), b.extract<16>(1))).to_vector<float>());
#elif __AIE_ARCH__ != 20 && ZK_FP == 1
  return aie::accum<accfloat, 32>(::mul_elem_32_accuracy_fast(a, b)).to_vector<float>();
#elif __AIE_ARCH__ != 20 && ZK_FP == 2
  return aie::accum<accfloat, 32>(::mul_elem_32_accuracy_low(a, b)).to_vector<float>();
#else
  return aie::mul(a, b).to_vector<float>();
#endif
}
inline aie::accum<accfloat, 32> zk_macf(aie::accum<accfloat, 32> c, aie::vector<float, 32> a,
                                       aie::vector<float, 32> b) {
#if __AIE_ARCH__ == 20 && (ZK_FP == 1 || ZK_FP == 2)
  return aie::concat(aie::accum<accfloat, 16>(ZK_MAC16(a.extract<16>(0), b.extract<16>(0), c.extract<16>(0))),
                     aie::accum<accfloat, 16>(ZK_MAC16(a.extract<16>(1), b.extract<16>(1), c.extract<16>(1))));
#elif __AIE_ARCH__ != 20 && ZK_FP == 1
  return ::mac_elem_32_accuracy_fast(a, b, c, 0, 0, 0);
#elif __AIE_ARCH__ != 20 && ZK_FP == 2
  return ::mac_elem_32_accuracy_low(a, b, c, 0, 0, 0);
#else
  return aie::mac(c, a, b);
#endif
}

#if __AIE_ARCH__ != 20
// ZK_FP 3: the same three bfloat16 products as "low", with the splits of
// operands used twice made once (the weight scales of a block for every
// quarter of the vectors).
struct zk_bf2 {
  v32bfloat16 h, l;  // x ~ h + l
};
inline zk_bf2 zk_split(v32accfloat x) {
  zk_bf2 r;
  r.h = to_v32bfloat16(x);
  r.l = to_v32bfloat16(msc_elem_32(r.h, broadcast_one_to_v32bfloat16(), x));
  return r;
}
// acc + a b (a.l b.l dropped)
inline v32accfloat zk_mac3(zk_bf2 a, zk_bf2 b, v32accfloat acc) {
  return mac_elem_32(a.h, b.h, mac_elem_32(a.h, b.l, mac_elem_32(a.l, b.h, acc)));
}
inline v32accfloat zk_mul3(zk_bf2 a, zk_bf2 b) {
  return mac_elem_32(a.h, b.h, mac_elem_32(a.h, b.l, mul_elem_32(a.l, b.h)));
}
#endif

// nq: quarters of 4 vectors computed (the others' outputs are left as
// they are): fewer vectors cost less float work, the same integer work.
template <int W>
inline void zk_gemvw(const int8_t *__restrict w, const int8_t *__restrict qa,
                     const float *__restrict sa, float *__restrict acc, int32_t kt,
                     int32_t off, int32_t nq = W / 4) {
  constexpr int L = 8 * W;  // lanes: W vectors x 8 rows
  constexpr int Q = W / 4;  // the float work in quarters of 4 vectors (32 lanes)
  qa += kt * ZK_K * W;
  sa += kt * 8 * W;
  using MM = aie::mmul<W, 8, 8, int8_t, int8_t>;
  const aie::vector<int32_t, 32> magic_i = aie::broadcast<int32_t, 32>(0x4B400000);
  const aie::vector<float, 32> magic_f = aie::broadcast<float, 32>(12582912.0f);
  // sum[h][q]: rows 8 h .. 8 h + 7 of vectors 4 q .. 4 q + 3
  aie::accum<accfloat, 32> sum[2][Q];
  for (int h = 0; h < 2; h++)
    for (int q = 0; q < nq; q++) sum[h][q].from_vector(aie::load_v<32>(acc + off + L * h + 32 * q));
#pragma clang loop unroll(disable)
  for (int b = 0; b < 8; b++) {
    const int8_t *ab = qa + 4 * L * b;
    MM m0, m1;
    m0.mul(aie::load_v<L>(ab), zk_wop(w, 8 * b));
    m1.mul(aie::load_v<L>(ab), zk_wop(w, 8 * b + 4));
    for (int ks = 1; ks < 4; ks++) {
      m0.mac(aie::load_v<L>(ab + L * ks), zk_wop(w, 8 * b + ks));
      m1.mac(aie::load_v<L>(ab + L * ks), zk_wop(w, 8 * b + 4 + ks));
    }
    // scale[v][r] = sa[b][v] * ws[b][r]
    const v16f wsb = zk_wsc(w, b);
    const aie::vector<float, 8> w0 = wsb.extract<8>(0), w1 = wsb.extract<8>(1);
    const aie::vector<float, 32> wr0 = aie::concat(w0, w0, w0, w0), wr1 = aie::concat(w1, w1, w1, w1);
    const aie::vector<int32_t, L> i0 = m0.template to_vector<int32_t>(), i1 = m1.template to_vector<int32_t>();
#if __AIE_ARCH__ != 20 && ZK_FP == 3
    const zk_bf2 ws0 = zk_split((v32accfloat)(v32float)wr0), ws1 = zk_split((v32accfloat)(v32float)wr1);
#pragma clang loop unroll(disable)
    for (int q = 0; q < nq; q++) {
      const float *av = sa + W * b + 4 * q;
      const aie::vector<float, 32> ar =
          aie::concat(aie::broadcast<float, 8>(av[0]), aie::broadcast<float, 8>(av[1]),
                      aie::broadcast<float, 8>(av[2]), aie::broadcast<float, 8>(av[3]));
      const zk_bf2 as = zk_split((v32accfloat)(v32float)ar);
      const aie::vector<float, 32> d0 =
          aie::sub(aie::add(i0.template extract<32>(q), magic_i).template cast_to<float>(), magic_f);
      const aie::vector<float, 32> d1 =
          aie::sub(aie::add(i1.template extract<32>(q), magic_i).template cast_to<float>(), magic_f);
      sum[0][q] = zk_mac3(zk_split((v32accfloat)(v32float)d0), zk_split(zk_mul3(ws0, as)), sum[0][q]);
      sum[1][q] = zk_mac3(zk_split((v32accfloat)(v32float)d1), zk_split(zk_mul3(ws1, as)), sum[1][q]);
    }
#else
#pragma clang loop unroll(disable)
    for (int q = 0; q < nq; q++) {
      const float *av = sa + W * b + 4 * q;
      const aie::vector<float, 32> ar =
          aie::concat(aie::broadcast<float, 8>(av[0]), aie::broadcast<float, 8>(av[1]),
                      aie::broadcast<float, 8>(av[2]), aie::broadcast<float, 8>(av[3]));
      const aie::vector<float, 32> sc0 = zk_mulf(wr0, ar);
      const aie::vector<float, 32> sc1 = zk_mulf(wr1, ar);
      const aie::vector<float, 32> d0 =
          aie::sub(aie::add(i0.template extract<32>(q), magic_i).template cast_to<float>(), magic_f);
      const aie::vector<float, 32> d1 =
          aie::sub(aie::add(i1.template extract<32>(q), magic_i).template cast_to<float>(), magic_f);
      sum[0][q] = zk_macf(sum[0][q], d0, sc0);
      sum[1][q] = zk_macf(sum[1][q], d1, sc1);
    }
#endif
  }
  for (int h = 0; h < 2; h++)
    for (int q = 0; q < nq; q++) aie::store_v(acc + off + L * h + 32 * q, sum[h][q].template to_vector<float>());
}

void zk_gemv4(const int8_t *__restrict w, const int8_t *__restrict qa4,
              const float *__restrict sa4, float *__restrict acc, int32_t kt,
              int32_t off) {
  zk_gemvw<4>(w, qa4, sa4, acc, kt, off);
}
#if __AIE_ARCH__ != 20
void zk_gemv8(const int8_t *__restrict w, const int8_t *__restrict qa8,
              const float *__restrict sa8, float *__restrict acc, int32_t kt,
              int32_t off, int32_t nq = 2) {
  zk_gemvw<8>(w, qa8, sa8, acc, kt, off, nq);
}
#endif

// st[0] = mean, st[1] = 1 / sqrt(var + eps) of x[0..d).
void zk_ln_stats(const float *__restrict x, float *__restrict st, int32_t d) {
  a16f s;
  s.from_vector(splat(0.0f));
  for (int i = 0; i < d; i += 16) s = aie::add(s, aie::load_v<16>(x + i));
  const float inv_d = 1.0f / d;  // d is a compile-time constant at the call
  float mean = mulv(splat(aie::reduce_add(s.to_vector<float>())), inv_d)[0];
  v16f mv = splat(mean);
  a16f q;
  q.from_vector(splat(0.0f));
  for (int i = 0; i < d; i += 16) {
    v16f c = subv(aie::load_v<16>(x + i), mv);
    q = aie::mac(q, c, c);
  }
  v16f var = mulv(splat(aie::reduce_add(q.to_vector<float>())), inv_d);
  v16f r = rsqrt(addv(var, splat(1e-5f)));
  st[0] = mean;
  st[1] = r[0];
}

// Layer norm of blocks blk0 .. blk0 + nblk of x (32 floats each) with the
// (gamma 32, beta 32) pairs at gb + gb_off, into h (same block index).
void zk_ln_apply(const float *__restrict x, const float *__restrict gb,
                 const float *__restrict st, float *__restrict h, int32_t gb_off,
                 int32_t blk0, int32_t nblk) {
  v16f mv = splat(st[0]);
  v16f rv = splat(st[1]);
  gb += gb_off;
  for (int i = 0; i < nblk; i++) {
    int b = blk0 + i;
    for (int u = 0; u < 32; u += 16) {
      v16f t = mulv(subv(aie::load_v<16>(x + 32 * b + u), mv), rv);
      a16f y;
      y.from_vector(aie::load_v<16>(gb + 64 * i + 32 + u));
      aie::store_v(h + 32 * b + u, aie::mac(y, t, aie::load_v<16>(gb + 64 * i + u)).to_vector<float>());
    }
  }
}

// Quantizes x[0 .. 32 nblk) into qa / sa from block blk0 on.
void zk_quant(const float *__restrict x, int8_t *__restrict qa,
              float *__restrict sa, int32_t blk0, int32_t nblk) {
  quant_v(x, nblk, qa + 32 * blk0, sa + blk0);
}

// out[out_off ..+16) = acc[acc_off..] + bias[bias_off..], then
// mode 1: + res[res_off..]; mode 2: GELU (tanh form).
void zk_fin(const float *__restrict acc, const float *__restrict bias,
            const float *__restrict res, float *__restrict out, int32_t acc_off,
            int32_t bias_off, int32_t res_off, int32_t out_off, int32_t mode) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  v16f y = addv(aie::load_v<16>(acc + acc_off), aie::load_v<16>(bias + bias_off));
  if (mode == 1) {
    y = addv(y, aie::load_v<16>(res + res_off));
  } else if (mode == 2) {
    // gelu(x) = x / (1 + exp(-2 z)), z = sqrt(2 / pi) (x + 0.044715 x^3)
    v16f x2 = mulv(y, y);
    v16f z = mulv(y, addv(splat(0.7978845608f), mulv(x2, splat(0.7978845608f * 0.044715f))));
    // exp argument clamped (gelu(x) = -0 for very negative x, no inf / inf)
    v16f e = expv(aie::min(mulv(z, splat(-2.0f)), splat(80.0f)));
    y = mulv(y, recip(addv(splat(1.0f), e)));
  }
  aie::store_v(out + out_off, y);
}

// dst[dst_off + i] = src[src_off + i], n a multiple of 16.
void zk_copy(const float *__restrict src, float *__restrict dst, int32_t src_off,
             int32_t dst_off, int32_t n) {
  for (int i = 0; i < n; i += 16) aie::store_v(dst + dst_off + i, aie::load_v<16>(src + src_off + i));
}

// A gathered attention-output object (step s of every head, 16 floats each)
// into the attention vector [head][64].
void zk_take_heads(const float *__restrict obj, float *__restrict dst, int32_t s,
                   int32_t nh) {
  for (int j = 0; j < nh; j++) aie::store_v(dst + 64 * j + 16 * s, aie::load_v<16>(obj + 16 * j));
}

// Attention state: [0:32] q / sqrt(64) as 64 bfloat16, [64:80] m (lane 0),
// [80:96] s, [96:160] acc. Starts with the new position (k, v in qkv),
// whose key and value then become bfloat16 in place (qkv[64:128]: k 64 |
// v 64, as the cache holds them).
void zk_attn_init(float *__restrict qkv, float *__restrict st) {
  a16f d;
  d.from_vector(splat(0.0f));
  for (int i = 0; i < 64; i += 16) {
    v16f q = mulv(aie::load_v<16>(qkv + i), splat(0.125f));
    d = aie::mac(d, q, aie::load_v<16>(qkv + 64 + i));
    aie::store_v(st + 96 + i, aie::load_v<16>(qkv + 128 + i));
    a16f qa;
    qa.from_vector(q);
    aie::store_v((bfloat16 *)st + i, qa.to_vector<bfloat16>());
  }
  aie::store_v(st + 64, splat(aie::reduce_add(d.to_vector<float>())));
  aie::store_v(st + 80, splat(1.0f));
  // each write lands below what is still to be read
#pragma clang loop unroll(disable)
  for (int i = 0; i < 128; i += 16) {
    a16f a;
    a.from_vector(aie::load_v<16>(qkv + 64 + i));
    aie::store_v((bfloat16 *)(qkv + 64) + i, a.to_vector<bfloat16>());
  }
}

// Folds positions 0 .. n-1 (n = pos - ZK_KP t clamped to 0..ZK_KP) of a
// cache tile ([ZK_KP][k 64 | v 64] bfloat16) into the state, whose q is
// then bfloat16 (st[0:32] as 64 bfloat16; online softmax).
__attribute__((noinline)) void zk_attn_tile(const bfloat16 *__restrict kv, float *__restrict st, int32_t pos,
                  int32_t t) {
  aie::set_rounding(aie::rounding_mode::conv_even);
  int n = pos - ZK_KP * t;
  if (n > ZK_KP) n = ZK_KP;
  if (n <= 0) return;
  const bfloat16 *q = (const bfloat16 *)st;
  const aie::vector<bfloat16, 32> q0 = aie::load_v<32>(q), q1 = aie::load_v<32>(q + 32);
  v16f sc = splat(-3.0e38f);
  for (int p = 0; p < n; p++) {
    const bfloat16 *k = kv + 128 * p;
    aie::accum<accfloat, 32> d = aie::mul(q0, aie::load_v<32>(k));
    d = aie::mac(d, q1, aie::load_v<32>(k + 32));
    sc = aie::shuffle_down_fill(sc, splat(aie::reduce_add(d.to_vector<float>())), 1);
  }
  // sc lanes 16 - n .. 15 hold the scores of positions 0 .. n - 1.
  v16f m = aie::load_v<16>(st + 64);
  v16f mn = aie::max(m, splat(aie::reduce_max(sc)));
  v16f pr = expv(subv(sc, mn));  // 0 in the unused lanes
  v16f alpha = expv(subv(m, mn));
  aie::store_v(st + 80, addv(mulv(aie::load_v<16>(st + 80), alpha), splat(aie::reduce_add(pr))));
  aie::store_v(st + 64, mn);
  for (int h = 0; h < 2; h++) {
    aie::accum<accfloat, 32> acc;
    acc.from_vector(aie::concat(mulv(aie::load_v<16>(st + 96 + 32 * h), alpha),
                                mulv(aie::load_v<16>(st + 112 + 32 * h), alpha)));
    for (int p = 0; p < n; p++)
      acc = aie::mac(acc, aie::load_v<32>(kv + 128 * p + 64 + 32 * h), (bfloat16)pr[16 - n + p]);
    aie::store_v(st + 96 + 32 * h, acc.to_vector<float>());
  }
}

// out[out_off .. + 64) = acc / s.
void zk_attn_out(const float *__restrict st, float *__restrict out, int32_t out_off) {
  v16f r = recip(aie::load_v<16>(st + 80));
  for (int i = 0; i < 64; i += 16) aie::store_v(out + out_off + i, mulv(aie::load_v<16>(st + 96 + i), r));
}

}  // namespace

#endif  // ZENZ_KERNELS_H_
