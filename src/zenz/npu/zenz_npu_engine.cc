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

// The zenz NPU engine (zenz_npu_api.h) on XRT: the fused decoder of
// zenz_npu.py, one invocation per pass of up to n_batch tokens. Built per
// model shape with the design's instruction builder (-DTXN_CPP=".../txn.cpp")
// by build_engine.sh.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "xrt/xrt_bo.h"
#include "xrt/xrt_device.h"
#include "xrt/xrt_hw_context.h"
#include "xrt/xrt_kernel.h"
#include "zenz/zenz_npu_api.h"
#include TXN_CPP

namespace {

constexpr int kTileF = 1152;  // floats of a weight / cache tile
constexpr int kNV = 6144;     // padded vocabulary
constexpr int kKP = 16;       // positions of a cache tile
constexpr int kPosF = 64;     // floats of a position's key and value (bfloat16)

}  // namespace

struct ZenzNpu {
  const bool prof = std::getenv("ZENZ_NPU_PROF") != nullptr;
  int prof_n = 0;
  double prof_us[5] = {};
  std::map<std::string, long long> meta;
  int cpc = 0, d = 0, ctx = 0, vocab = 0, layers = 0, heads = 0, nb = 1, slots = 0, nxt = 0;
  // cache [layer][position tile][slot][head][kKP][k 64 | v 64] (bfloat16, padded)
  size_t kv_floats = 0, kv_ptile_floats = 0, kv_layer_floats = 0, io_floats = 0, xf = 0;
  size_t head_tile = 0;  // one slot's tile of a layer: heads x kTileF
  size_t weights_bytes = 0;
  std::vector<float> embed;  // token embeddings [vocab][d], then positions
  xrt::device device;
  xrt::kernel kernel;
  std::unique_ptr<xrt::hw_context> hw;
  xrt::bo bo_w, bo_io, bo_instr, bo_kv;
  size_t instr_words = 0;
  std::vector<float> out;  // one pass's logits [n][kNV]

  bool Open(const std::string& dir, std::string* err) {
    std::ifstream mf(dir + "/meta.txt");
    std::string k;
    long long v;
    while (mf >> k >> v) meta[k] = v;
    cpc = meta["cpc"], d = meta["d"], ctx = meta["ctx"], vocab = meta["vocab"];
    layers = meta["layers"], heads = meta["heads"], nb = meta["nb"], slots = meta["slots"];
    nxt = meta["nxt"];
    kv_floats = meta["kv_floats"], kv_ptile_floats = meta["kv_ptile_floats"];
    kv_layer_floats = meta["kv_layer_floats"], io_floats = meta["io_floats"], xf = meta["xf"];
    head_tile = static_cast<size_t>(heads) * kTileF;
    if (!cpc || !d || !ctx || !vocab || !kv_floats || !io_floats || !nb || !slots || !heads) {
      *err = "bad or missing " + dir + "/meta.txt";
      return false;
    }
    weights_bytes = meta["weights_bytes"];
    if (!weights_bytes) {
      *err = "bad or missing " + dir + "/meta.txt";
      return false;
    }
    embed.assign((static_cast<size_t>(vocab) + 1024) * d, 0.0f);
    try {
      device = xrt::device(0);
      xrt::xclbin xclbin(dir + "/final.xclbin");
      device.register_xclbin(xclbin);
      hw = std::make_unique<xrt::hw_context>(device, xclbin.get_uuid());
      kernel = xrt::kernel(*hw, "MLIR_AIE");
      bo_w = xrt::bo(device, weights_bytes, XRT_BO_FLAGS_HOST_ONLY, kernel.group_id(3));
      bo_kv = xrt::bo(device, kv_floats * 4, XRT_BO_FLAGS_HOST_ONLY, kernel.group_id(4));
      std::memset(bo_kv.map<void*>(), 0, kv_floats * 4);
      bo_kv.sync(XCL_BO_SYNC_BO_TO_DEVICE);
      bo_io = xrt::bo(device, io_floats * 4, XRT_BO_FLAGS_HOST_ONLY, kernel.group_id(5));
      std::memset(bo_io.map<void*>(), 0, io_floats * 4);
      bo_io.sync(XCL_BO_SYNC_BO_TO_DEVICE);
      auto words = generate_txn_main_sequence(1, 1, 0, 1, 0, 0, kPosF);
      if (!words) {
        *err = "instruction builder failed";
        return false;
      }
      instr_words = words->size() + 256;
      bo_instr = xrt::bo(device, instr_words * 4, XCL_BO_FLAGS_CACHEABLE, kernel.group_id(1));
    } catch (const std::exception& ex) {
      *err = std::string("XRT: ") + ex.what();
      return false;
    }
    out.resize(static_cast<size_t>(nb) * kNV);
    return true;
  }

  // One pass of n <= nb elements: tokens[e] at pos[e]; beams: element e in
  // slot slot0 + e (one cache read each), else all in slot0 (pos[e] =
  // pos[0] + e, within one cache tile). Logits to out.
  int Pass(int slot0, const int* tokens, const int* pos, int n, bool beams) {
    const int p0 = pos[0];
    if (n < 1 || n > nb || slot0 < 0 || slot0 + (beams ? n : 1) > slots || p0 < 0 ||
        pos[n - 1] >= ctx) {
      return -1;
    }
    for (int e = 0; e < n; ++e) {
      if (tokens[e] < 0 || tokens[e] >= vocab) return -1;
    }
    try {
      using Clock = std::chrono::steady_clock;
      const auto t0 = Clock::now();
      auto words = generate_txn_main_sequence(
          n, beams ? n : 1, p0, p0 / kKP + 1, static_cast<int32_t>(slot0 * head_tile),
          static_cast<int32_t>((p0 / kKP) * kv_ptile_floats + (p0 % kKP) * kPosF),
          beams ? static_cast<int32_t>(head_tile) : kPosF);
      if (!words || words->size() > instr_words) return -2;
      const auto t1 = Clock::now();
      std::memcpy(bo_instr.map<void*>(), words->data(), words->size() * 4);
      bo_instr.sync(XCL_BO_SYNC_BO_TO_DEVICE, words->size() * 4, 0);
      const auto t2 = Clock::now();
      float* io = bo_io.map<float*>();
      // x of the elements: one tile per core with its rows [NB][64]
      // (rows s R + 32 j + r: run s < 2 of 32, R = 32 heads)
      const int R = 32 * heads;
      for (int e = 0; e < n; ++e) {
        const float* te = embed.data() + static_cast<size_t>(tokens[e]) * d;
        const float* pe = embed.data() + (static_cast<size_t>(vocab) + pos[e]) * d;
        for (int i = 0; i < d; ++i) {
          const int s = i / R, j = (i % R) / 32, r = i % 32;
          io[static_cast<size_t>(j) * kTileF + e * 64 + s * 32 + r] = te[i] + pe[i];
        }
      }
      bo_io.sync(XCL_BO_SYNC_BO_TO_DEVICE, xf * 4, 0);
      const auto t3 = Clock::now();
      auto run = kernel(3, bo_instr, static_cast<unsigned>(words->size()), bo_w, bo_kv, bo_io);
      if (run.wait(std::chrono::milliseconds(3000)) != ERT_CMD_STATE_COMPLETED) return -3;
      const auto t4 = Clock::now();
      // logits objects: [step][element][core][32 rows], step s holding rows
      // s R + 32 j .. of core j: rows in order
      bo_io.sync(XCL_BO_SYNC_BO_FROM_DEVICE, static_cast<size_t>(n) * kNV * 4, xf * 4);
      for (int s = 0; s < kNV / R; ++s)
        for (int e = 0; e < n; ++e)
          std::memcpy(out.data() + static_cast<size_t>(e) * kNV + s * R,
                      io + xf + (static_cast<size_t>(s) * n + e) * R, R * 4);
      if (prof) {  // ZENZ_NPU_PROF: host-side phases of the passes, us
        const auto t5 = Clock::now();
        const std::chrono::steady_clock::time_point ts[] = {t0, t1, t2, t3, t4, t5};
        for (int i = 0; i < 5; ++i)
          prof_us[i] += std::chrono::duration<double, std::micro>(ts[i + 1] - ts[i]).count();
        if (++prof_n % 200 == 0) {
          std::fprintf(stderr,
                       "zenz_npu %d passes, us/pass: txn %.1f instr sync %.1f input %.1f "
                       "run+wait %.1f output %.1f (%zu instr words)\n",
                       prof_n, prof_us[0] / prof_n, prof_us[1] / prof_n, prof_us[2] / prof_n,
                       prof_us[3] / prof_n, prof_us[4] / prof_n, words->size());
        }
      }
      if (const char* dump = std::getenv("ZENZ_NPU_DUMP")) {  // debug: the whole IO buffer
        bo_io.sync(XCL_BO_SYNC_BO_FROM_DEVICE, io_floats * 4, 0);
        if (std::FILE* f = std::fopen(dump, "wb")) {
          std::fwrite(io, 4, io_floats, f);
          std::fclose(f);
        }
      }
    } catch (const std::exception&) {
      return -4;
    }
    return 0;
  }

  int Eval(int slot, const int* tokens, int n, int pos, float* logits, bool last_only) {
    int p[16];
    for (int i = 0; i < n;) {
      // a pass: up to nb positions, not crossing a cache tile
      int m = std::min({n - i, nb, kKP - (pos + i) % kKP});
      for (int e = 0; e < m; ++e) p[e] = pos + i + e;
      if (int r = Pass(slot, tokens + i, p, m, false)) return r;
      for (int e = 0; e < m; ++e) {
        if (last_only && i + e != n - 1) continue;
        std::memcpy(logits + (last_only ? 0 : static_cast<size_t>(i + e) * vocab),
                    out.data() + static_cast<size_t>(e) * kNV, vocab * 4);
      }
      i += m;
    }
    return 0;
  }

  int EvalBeams(int slot0, const int* tokens, int n, int pos, float* logits) {
    int p[16];
    for (int i = 0; i < n;) {
      int m = std::min(n - i, nb);
      for (int e = 0; e < m; ++e) p[e] = pos;
      if (int r = Pass(slot0 + i, tokens + i, p, m, true)) return r;
      for (int e = 0; e < m; ++e)
        std::memcpy(logits + static_cast<size_t>(i + e) * vocab, out.data() + static_cast<size_t>(e) * kNV,
                    vocab * 4);
      i += m;
    }
    return 0;
  }

  // Cache entries of positions p0 .. p1 - 1, slot src -> dst.
  void Copy(int src, int dst, int p0, int p1) {
    if (src == dst || p1 <= p0 || src < 0 || dst < 0 || src >= slots || dst >= slots) return;
    p1 = std::min(p1, ctx);
    float* kv = bo_kv.map<float*>();
    const size_t t0 = p0 / kKP, t1 = (p1 + kKP - 1) / kKP;
    for (int l = 0; l < layers; ++l) {
      // the tiles' range of this layer (all slots), synced as a whole
      const size_t r0 = l * kv_layer_floats + t0 * kv_ptile_floats;
      const size_t rn = (t1 - t0) * kv_ptile_floats;
      bo_kv.sync(XCL_BO_SYNC_BO_FROM_DEVICE, rn * 4, r0 * 4);
      for (size_t t = t0; t < t1; ++t) {
        const size_t base = l * kv_layer_floats + t * kv_ptile_floats;
        const int a = std::max<int>(p0, t * kKP), b = std::min<int>(p1, t * kKP + kKP);
        float* d = kv + base + dst * head_tile;
        const float* s = kv + base + src * head_tile;
        if (b - a == kKP) {
          std::memcpy(d, s, head_tile * 4);
        } else {
          for (int h = 0; h < heads; ++h)
            std::memcpy(d + h * kTileF + (a % kKP) * kPosF, s + h * kTileF + (a % kKP) * kPosF,
                        (b - a) * kPosF * 4);
        }
      }
      bo_kv.sync(XCL_BO_SYNC_BO_TO_DEVICE, rn * 4, r0 * 4);
    }
  }
};

#define EXPORT __attribute__((visibility("default")))

extern "C" {

EXPORT int zenz_npu_api_version(void) { return ZENZ_NPU_API_VERSION; }

EXPORT ZenzNpu* zenz_npu_open(const char* dir, char* err, size_t err_size) {
  auto npu = std::make_unique<ZenzNpu>();
  std::string e;
  if (!npu->Open(dir, &e)) {
    if (err && err_size) std::snprintf(err, err_size, "%s", e.c_str());
    return nullptr;
  }
  return npu.release();
}

EXPORT void zenz_npu_close(ZenzNpu* npu) { delete npu; }

EXPORT void* zenz_npu_weights(ZenzNpu* npu, size_t* bytes) {
  *bytes = npu->weights_bytes;
  return npu->bo_w.map<void*>();
}

EXPORT float* zenz_npu_embeddings(ZenzNpu* npu, size_t* floats) {
  *floats = npu->embed.size();
  return npu->embed.data();
}

EXPORT int zenz_npu_load(ZenzNpu* npu) {
  try {
    npu->bo_w.sync(XCL_BO_SYNC_BO_TO_DEVICE);
  } catch (const std::exception&) {
    return -4;
  }
  return 0;
}
EXPORT int zenz_npu_n_vocab(const ZenzNpu* npu) { return npu->vocab; }
EXPORT int zenz_npu_n_ctx(const ZenzNpu* npu) { return npu->ctx; }
EXPORT int zenz_npu_n_slots(const ZenzNpu* npu) { return npu->slots; }
EXPORT int zenz_npu_n_batch(const ZenzNpu* npu) { return npu->nb; }

EXPORT int zenz_npu_eval(ZenzNpu* npu, int slot, const int* tokens, int n, int pos, float* logits,
                         int last_only) {
  return npu->Eval(slot, tokens, n, pos, logits, last_only != 0);
}

EXPORT int zenz_npu_eval_beams(ZenzNpu* npu, int slot0, const int* tokens, int n, int pos,
                               float* logits) {
  return npu->EvalBeams(slot0, tokens, n, pos, logits);
}

EXPORT void zenz_npu_copy(ZenzNpu* npu, int src, int dst, int p0, int p1) { npu->Copy(src, dst, p0, p1); }

}  // extern "C"
