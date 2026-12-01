# Copyright 2026, Masahito Suzuki.
# All rights reserved.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions are
# met:
#
#     * Redistributions of source code must retain the above copyright
# notice, this list of conditions and the following disclaimer.
#     * Redistributions in binary form must reproduce the above
# copyright notice, this list of conditions and the following disclaimer
# in the documentation and/or other materials provided with the
# distribution.
#     * Neither the name of the copyright holder nor the names of its
# contributors may be used to endorse or promote products derived from
# this software without specific prior written permission.
#
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
# "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
# LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
# A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
# OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
# SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
# LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
# DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
# THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
# (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
# OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

# The fused zenz (GPT-2) decoder on the NPU array (XDNA1 npu1, XDNA2 npu2): one invocation runs up
# to NB tokens (a prompt chunk, or beams) through every layer and the LM
# head on one pass over the weights.
#
# Cores: one per attention head (H = 8, 12 or 16), cpc = H / NC per column
# on NC columns (--cols: 4; on XDNA2 also 6 or 8).
# Core j = c * cpc + k sits in column c, chain position k (0 = top row).
# Each core owns its head (q, k, v rows, attention), 64 rows of the
# embedding in runs of 32 (rows s * 32 H + 32 j + r, s < 2, r < 32: the
# rows its GEMVs produce) and 256 of the feed-forward width. It keeps the
# residual stream of its rows only; layer norms combine the cores' sums in
# one gathered step, then each core normalizes and quantizes its own rows.
# GEMV inputs are broadcast as int8 runs of 32 with their scales, and each
# taker puts the runs at their places, so the weights keep their column
# order: a q8_0 GGUF's blocks are used as they are.
#
# Data movement:
# - weight lanes: two per column (shim MM2S 0 and 1; one for cpc = 1), each
#   split in its column's memtile to its cores (lane 0: the first
#   ceil(cpc / 2) cores); a lane of one core may go straight to it;
#   a lane streams its cores' tiles (4608-byte tiles, zenz/npu_pack.h) in consumption
#   order: the input (each core's rows of x), then per layer a parameter
#   tile (biases, layer norms), the head's q, k, v rows, the head's
#   key/value cache tiles (from the cache buffer), the rest of the layer,
#   and finally the LM head's rows.
# - on-chip all-gather ("rounds"): every core emits gathered objects as
#   pieces of 16 floats; a column's pieces are chained through its cores
#   (shared memory) to the bottom core, the columns are joined in one
#   memtile (NC > 4: columns 0-3 in one, their part and the others in a
#   second, for the memtiles' 6 input channels) and broadcast back to every core and to the shim, which drains
#   them to DDR: the new keys / values into the cache, the logits, and a log
#   of the other objects. Rounds per layer: LN statistics and int8 rows
#   (twice), keys / values and attention outputs, up projection outputs.
#   No runtime-sequence synchronization between phases.
# - the core program is one loop over phases (zenz_design.cc zd_plan,
#   zd_tile): program memory (16 KB a core) is the tightest resource.
#
# Per call the host passes the elements, the cache reads (position tiles,
# slots) and the cache offset of the new keys / values; the instruction
# stream is built by aiecc's C++ builder (txn.cpp), run by
# zenz_npu_engine.cc.
#
# The weights are packed from the model at load (zenz/npu_pack.h).
#
#   python zenz_npu.py OUTDIR --shape L,d,ff,H  # meta.txt, final.xclbin, txn.cpp
#   build_engine.sh OUTDIR                     # OUTDIR/libzenz_npu.so
import math
import os

import numpy as np

ROWS = 16
TILE = 4608
TILE_F = TILE // 4
NV = 6144  # vocabulary padded to a multiple of H * 16 for H = 8, 12, 16
KP = 16  # positions of a cache tile (zenz_kernels.h ZK_KP)
LAG = int(os.environ.get("ZN_LAG", "2"))  # gathered objects a core runs ahead of their consumption
GDEPTH = int(os.environ.get("ZN_GDEPTH", "2"))  # gather / chain FIFO depth


class Cfg:
    def __init__(self, L, d, ff, H, ctx=512, nb=4, slots=11, q4=False, nc=4):
        self.L, self.d, self.ff, self.H, self.ctx = L, d, ff, H, ctx
        self.NC = nc  # columns (4; XDNA2: up to 8)
        self.Q4 = q4  # 4-bit weight tiles, two a weight object
        self.WOBJ = 2 if q4 else 1
        self.NB, self.NS = nb, slots  # tokens a pass; cache slots
        assert 1 <= nb <= 8
        self.W = 8 if nb > 4 else 4  # vectors of the batch GEMV (8: XDNA2 only)
        self.SCN = self.W // 4  # scale objects of the up projection's round
        self.NXT = 1  # input tiles a core (its rows of x, [NB][64])
        assert H % nc == 0 and d == 64 * H and d % 256 == 0 and ff % 256 == 0
        self.cpc = H // nc
        self.lanes = [[0]] if self.cpc == 1 else [[0], [1]] if self.cpc == 2 else \
            [[0, 1], [2]] if self.cpc == 3 else [[0, 1], [2, 3]]
        self.KT, self.KF = d // 256, ff // 256
        self.STEP = H * 16  # rows of a GEMV step (16 a core)
        self.NHS = NV // self.STEP
        self.P = 32  # floats of a core's piece of a gathered object
        self.OBJ = H * self.P  # floats of a gathered object
        # tiles per core of: the first layer's part 1, layer l's part 3 +
        # layer l + 1's part 1, the last layer's part 3 + the final norm/head
        # (a part 1 / the final part starts with a parameter tile)
        self.R1 = 1 + 12 * self.KT // self.WOBJ
        self.R3 = (4 * self.KT + 16 * self.KT + 4 * self.KF) // self.WOBJ
        self.FIN = 1 + self.NHS * self.KT // self.WOBJ
        self.PT = (ctx + KP) // KP + 1  # cache tiles (KP positions) per head
        # gathered objects other than keys / values: before the first layer
        # (LN1), per layer (attention outputs, LN2, up projection, the next
        # LN1 / the final norm)
        # (zenz_design.cc zd_plan: int8 rows of two elements an object)
        self.LOG0 = (nb + 5) // 2
        self.LOGN = 3 * ((nb + 1) // 2) + 2 * nb + 5 + self.SCN
        self.LOGL = self.LOGN * self.OBJ  # logged floats per layer

    @staticmethod
    def for_model(m, ctx=512, nb=4, slots=11, q4=False, nc=4):
        return Cfg(m.n_layer, m.d, m.ff, m.n_head, ctx, nb, slots, q4, nc)

    def seg_tiles(self, l):
        """Tiles per core of weight segment l (-1: the first part 1)."""
        if l < 0:
            return self.R1
        return self.R3 + (self.R1 if l < self.L - 1 else self.FIN)

    def lane_segments(self, n):
        """Byte offsets and sizes of a lane's segments (n cores)."""
        segs, off = [], 0
        for l in range(-1, self.L):
            size = self.seg_tiles(l) * n * TILE
            segs.append((off, size))
            off += size
        return segs, off

    def blob_layout(self):
        """Per lane (column-major): (base offset, segments); blob size."""
        out, base = [], 0
        for c in range(self.NC):
            for lane in self.lanes:
                segs, size = self.lane_segments(len(lane))
                out.append((c, lane, base, segs))
                base += size
        return out, base

    # Key/value cache (bfloat16) of NS slots (one sequence each):
    # [layer][position tile PT][slot][head][KP positions][k 64 | v 64] (padded
    # to a tile; sizes in floats: 64 a position), so that
    # every DMA stride stays below 2^20 words (the shim BD's limit).
    def kv_head_floats(self):  # one slot's tile of a layer
        return self.H * TILE_F

    def kv_ptile_floats(self):  # a position tile of a layer, all slots
        return self.NS * self.kv_head_floats()

    def kv_layer_floats(self):
        return self.PT * self.kv_ptile_floats()

    def kv_floats(self):
        return self.L * self.kv_layer_floats()

    def kv_base(self, l, c):
        return l * self.kv_layer_floats() + c * self.cpc * TILE_F

    def kv_write(self, slot, pos):
        """Offset of a slot's position pos (key / value) in layer 0, head 0."""
        return slot * self.kv_head_floats() + (pos // KP) * self.kv_ptile_floats() + (pos % KP) * 64

    def xf(self):
        # input tiles: one per core, [H][TILE_F]
        return self.H * TILE_F

    def io_floats(self):
        # [input tiles | logits [NHS][NB][STEP] | activation log]
        return self.xf() + NV * self.NB + self.LOG0 * self.OBJ + self.L * self.LOGL

    def perm_d(self):
        """The embedding's rows by owner: p = 64 j + 32 s + r is row
        s R + 32 j + r (core j's rows, R = 32 H)."""
        H = self.H
        j, s, r = np.meshgrid(np.arange(H), np.arange(2), np.arange(32), indexing="ij")
        return (s * 32 * H + 32 * j + r).reshape(-1)


# ---------------------------------------------------------------- packing


# ---------------------------------------------------------------- design


def build(cfg, od):
    from aie.dialects.arith import CmpIPredicate, addi, cmpi, constant, index_cast, muli, select, shrsi, subi
    from aie.ir import IndexType
    from aie.extras.types import i32
    from aie.helpers.taplib import TensorAccessPattern
    from aie.iron import (Buffer, Kernel, ObjectFifo, Program, Runtime, TaskGroup, Worker,
                          WorkerRuntimeBarrier)
    from aie.iron.controlflow import if_, range_
    from aie.iron.device import Tile, from_name

    from npu_build import DEVICE, compile_design, compile_kernel, link_objects

    L, d, H, cpc, S, NB, P = cfg.L, cfg.d, cfg.H, cfg.cpc, cfg.OBJ, cfg.NB, cfg.P
    STACK = 0x1040 if DEVICE == "npu2" else 0xC00  # AIE2P code needs up to 4160 bytes
    os.makedirs(f"{od}/work", exist_ok=True)
    here = os.path.dirname(os.path.abspath(__file__))
    defs = [f"ZK_D={d}", f"ZK_FF={cfg.ff}", f"ZK_H={H}", f"ZK_CPC={cpc}", f"ZK_NB={NB}", f"ZK_NHS={cfg.NHS}",
            f"ZK_L={L}", f"ZK_NXT={cfg.NXT}", f"ZK_Q4={int(cfg.Q4)}",
            f"ZK_FP={os.environ.get('ZN_FP', '3' if DEVICE == 'npu2' else '0')}"]
    if DEVICE == "npu2":
        defs.append("ZD_TAKEV")  # vector takes (program memory: not on XDNA1)
    compile_kernel(f"{here}/zenz_design.cc", f"{od}/work/zdc.o",
                   defines=defs + ["ZD_HOT=0"] + os.environ.get("ZN_DEFS", "").split())
    compile_kernel(f"{here}/zenz_design.cc", f"{od}/work/zdh.o",
                   defines=defs + ["ZD_HOT=1"] + os.environ.get("ZN_HOT_DEFS", "").split(),
                   opt=os.environ.get("ZN_HOT_OPT", "-O2"))
    # one object: the cold kernels (-Oz) call the hot GEMV (-O2)
    link_objects([f"{od}/work/zdc.o", f"{od}/work/zdh.o"], f"{od}/work/zd.o")
    # zenz_design.cc's arena
    Wv = cfg.W
    A_SIZE = (NB * 64 + cfg.ff * Wv // 4 + (2 if Wv == 8 else 12) * 16 * Wv + 832 + NB * (192 + 160 + 64) + 16 + 16 + 8 * Wv
              + d * Wv // 32 + cfg.ff * Wv // 32 + d * Wv // 4 + NB * 64 + 16 + S)

    tile_ty = np.ndarray[(TILE,), np.dtype[np.int8]]
    bc_ty = np.ndarray[(S,), np.dtype[np.float32]]
    ch_ty = np.ndarray[(cpc * P,), np.dtype[np.float32]]
    ar_ty = np.ndarray[(A_SIZE,), np.dtype[np.float32]]
    rtp_ty = np.ndarray[(4,), np.dtype[np.int32]]
    pl_ty = np.ndarray[(8,), np.dtype[np.int32]]
    I = np.int32

    def K(name, *args):
        return Kernel(name, "zd.o", list(args))

    k_init = K("zd_init", ar_ty)
    k_plan = K("zd_plan", pl_ty, ar_ty, I, I, I, I, I)
    k_tile = K("zd_tile", tile_ty, ar_ty, I, I, I, I)
    k_em = K("zd_em", ar_ty, ch_ty, I, I, I, I)
    k_tk = K("zd_tk", bc_ty, ar_ty, I, I, I)
    k_chain = K("zd_chain", ch_ty, ch_ty, I)
    kernels = [k_init, k_plan, k_tile, k_em, k_tk, k_chain]
    R_LNS, R_LN1, R_LN2, R_A, R_C, R_LM = range(6)  # zenz_design.cc's round codes

    def v32(x):
        return x if isinstance(x, int) else index_cast(i32(), x)

    def c32(x):
        return constant(i32(), x)

    def half(x):
        return shrsi(x, c32(1))

    def sel(cond, a, b):
        return select(cond, a if not isinstance(a, int) else c32(a), b if not isinstance(b, int) else c32(b))

    def idx(x):
        return index_cast(IndexType.get(), x)

    NC = cfg.NC
    GCOL = 1
    bc = ObjectFifo(bc_ty, name="bc", depth=GDEPTH)
    if NC <= 4:
        # one memtile joins the columns' pieces (a memtile has 6 input
        # channels, two of them taken by its column's weight lanes)
        gj = bc.prod().join([c * cpc * P for c in range(NC)], obj_types=[ch_ty] * NC,
                            names=[f"g{c}" for c in range(NC)], tile=Tile(GCOL, 1), depths=[GDEPTH] * NC)
        BCOL = GCOL
    else:
        # columns 0-3 are joined in column 1's memtile, their part joined
        # with the other columns' in column 5's, which broadcasts
        BCOL = 5
        top = bc.prod().join([0] + [c * cpc * P for c in range(4, NC)],
                             obj_types=[np.ndarray[(4 * cpc * P,), np.dtype[np.float32]]] + [ch_ty] * (NC - 4),
                             names=["g03"] + [f"g{c}" for c in range(4, NC)], tile=Tile(BCOL, 1),
                             depths=[GDEPTH] * (NC - 3))
        gj = top[0].prod().join([c * cpc * P for c in range(4)], obj_types=[ch_ty] * 4,
                                names=[f"g{c}" for c in range(4)], tile=Tile(GCOL, 1),
                                depths=[GDEPTH] * 4) + top[1:]
    # A lane of one core goes from the shim straight to it when NC > 4 (the
    # broadcasting memtile's input channels are taken by the join; on
    # XDNA2 this is also a little faster), else through its column's
    # memtile as lanes of two cores do (ZN_DIRECT=1 / 0 to choose)
    direct = os.environ.get("ZN_DIRECT", "1" if NC > 4 else "0") == "1"
    lane_fifos, workers, rtps, bars = [], [], [], []
    for c in range(NC):
        chains = [ObjectFifo(ch_ty, name=f"ch{c}_{k}", depth=GDEPTH) for k in range(cpc - 1)]
        core_w = {}
        for li, lane in enumerate(cfg.lanes):
            n = len(lane)
            lf = ObjectFifo(np.ndarray[(n * TILE,), np.dtype[np.int8]], name=f"w{c}_{li}", depth=2)
            if direct and n == 1:
                core_w[lane[0]] = lf
                lane_fifos.append((c, li, lane, lf))
                continue
            subs = lf.cons().split([TILE * i for i in range(n)], obj_types=[tile_ty] * n,
                                   names=[f"w{c}_{li}_{i}" for i in range(n)], tile=Tile(c, 1),
                                   depths=[2] * n)
            for i, k in enumerate(lane):
                core_w[k] = subs[i]
            lane_fifos.append((c, li, lane, lf))
        for k in range(cpc):
            j = c * cpc + k
            rtp = Buffer(rtp_ty, name=f"rtp{j}", use_write_rtp=True)
            bar = WorkerRuntimeBarrier()
            ar = Buffer(ar_ty, name=f"ar{j}")
            pl = Buffer(pl_ty, name=f"pl{j}")
            rtps.append(rtp)
            bars.append(bar)
            cin = chains[k - 1].cons() if k else None
            cout = chains[k].prod() if k < cpc - 1 else gj[c].prod()

            def core_fn(W, B, CIN, COUT, AR, RTP, BAR, PL, init, plan, tile, em, tk, chain, j=j, k=k):
                BAR.wait_for_value(1)
                nel = RTP[0]   # elements this pass
                ng = RTP[1]    # cache reads: 1 (one sequence) or nel (beams)
                hist = RTP[2]  # cached positions before the pass
                nkv = RTP[3]   # cache tiles per read
                BAR.release_with_value(1)
                init(AR)

                def consume(r, oi):
                    b = B.acquire(1)
                    tk(b, AR, r, oi, nel)
                    B.release(1)

                # The phases of the layers and the final one (zd_plan): the
                # tiles a phase takes (GEMVs, attention), then its round of
                # gathered objects (each core's piece of object o into the
                # chain, each taken LAG objects later). A phase's GEMVs end
                # before its round acquires the chain: a core waiting for
                # the core above it must not stop taking its tiles, or a lane
                # shared by the two stalls. One code path (program memory).
                for l in range_(L + 1):
                    for phi in range_(idx(sel(cmpi(CmpIPredicate.eq, v32(l), c32(L)), 3 + cfg.NHS // 2, 11))):
                        plan(PL, AR, v32(phi), v32(l), nel, ng, nkv)
                        for i in range_(idx(PL[0])):
                            t = W.acquire(1)
                            tile(t, AR, v32(i), nel, ng, hist)
                            W.release(1)
                        r, nobj = PL[1], PL[2]
                        with if_(cmpi(CmpIPredicate.sge, r, c32(0))):
                            for o in range_(idx(nobj)):
                                oi = v32(o)
                                ob = COUT.acquire(1)
                                if k:
                                    ci = CIN.acquire(1)
                                    chain(ci, ob, P * k)
                                    CIN.release(1)
                                em(AR, ob, k, r, oi, nel)
                                COUT.release(1)
                                with if_(cmpi(CmpIPredicate.sge, oi, c32(LAG))):
                                    consume(r, subi(oi, c32(LAG)))
                            for q in range_(LAG):
                                oq = addi(subi(nobj, c32(LAG)), v32(q))
                                with if_(cmpi(CmpIPredicate.sge, oq, c32(0))):
                                    consume(r, oq)

            row = 2 + cpc - 1 - k
            workers.append(Worker(core_fn, [core_w[k].cons(), bc.cons(depth=LAG + 1), cin, cout, ar, rtp, bar, pl]
                                  + kernels, tile=Tile(c, row), stack_size=STACK))

    layout, blob_size = cfg.blob_layout()
    W_ty = np.ndarray[(blob_size,), np.dtype[np.int8]]
    KV_ty = np.ndarray[(cfg.kv_floats(),), np.dtype[np.float32]]
    IO_ty = np.ndarray[(cfg.io_floats(),), np.dtype[np.float32]]
    XR = cfg.xf()
    LOGB = XR + NV * NB  # the activation log: before the layers, then per layer
    SS, TS = cfg.kv_head_floats(), cfg.kv_ptile_floats()  # slot, position tile strides

    def seq(Wb, KVb, IOb, nel, ng, hist, nkv, slot0, kvw, bstride, lane_h, bc_h):
        for i in range(H):
            rtps[i][0] = nel
            rtps[i][1] = ng
            rtps[i][2] = hist
            rtps[i][3] = nkv
            bars[i].set(1)

        def lin_tap(total, off, size):
            # contiguous bytes as [n, 4, 288 words]
            assert size % TILE == 0
            return TensorAccessPattern((total,), off, [1, size // TILE, 4, TILE // 4],
                                       [0, TILE, TILE // 4, 1])

        g0 = TaskGroup()
        bc_h.drain(IOb, tap=TensorAccessPattern(
            (cfg.io_floats(),), LOGB, [1, 1, half(addi(nel, c32(5))), S], [0, 0, S, 1]), group=g0)
        for (c, lane, base, segs), h in zip(layout, lane_h):
            n = len(lane)
            h.fill(IOb, tap=TensorAccessPattern((cfg.io_floats(),), (c * cpc + lane[0]) * TILE_F,
                                                [1, 1, n * 4, TILE_F // 4], [0, 0, TILE_F // 4, 1]), group=g0)
            off, size = segs[0]
            h.fill(Wb, tap=lin_tap(blob_size, base + off, size), group=g0, wait=True)
        pending = [g0]
        for l in range(L):
            # At most two groups in flight (16 BDs per shim tile): await the
            # one before last; the one just issued keeps the lanes fed.
            while len(pending) > 1:
                pending.pop(0).finish()
            g = TaskGroup()
            for (c, lane, base, segs), h in zip(layout, lane_h):
                n = len(lane)
                k0 = lane[0]
                # ng reads (beams: consecutive slots) of nkv tiles of this
                # lane's heads
                h.fill(KVb, tap=TensorAccessPattern(
                    (cfg.kv_floats(),), addi(slot0, c32(cfg.kv_base(l, c) + k0 * TILE_F)),
                    [ng, nkv, n * 4, TILE_F // 4], [SS, TS, TILE_F // 4, 1]), group=g)
                off, size = segs[l + 1]
                h.fill(Wb, tap=lin_tap(blob_size, base + off, size), group=g, wait=True)
            # the elements' new keys / values (bfloat16): element-major, 2
            # objects each
            bc_h.drain(KVb, tap=TensorAccessPattern(
                (cfg.kv_floats(),), addi(addi(slot0, kvw), c32(cfg.kv_base(l, 0))),
                [nel, 2, H, P], [bstride, P, TILE_F, 1]), group=g)
            bc_h.drain(IOb, tap=TensorAccessPattern(
                (cfg.io_floats(),), LOGB + cfg.LOG0 * S + l * cfg.LOGL, [1, 1, addi(addi(muli(half(addi(nel, c32(1))), c32(3)), muli(nel, c32(2))), c32(5 + cfg.SCN)), S],
                [0, 0, S, 1]), group=g, wait=(l < L - 1))
            if l == L - 1:
                bc_h.drain(IOb, tap=TensorAccessPattern(
                    (cfg.io_floats(),), XR, [1, 1, muli(nel, c32(cfg.NHS // 2)), S], [0, 0, S, 1]),
                    group=g, wait=True)
            pending.append(g)
        for g in pending:
            g.finish()

    rt = Runtime(seq, [W_ty, KV_ty, IO_ty] + [np.int32] * 7 +
                 [[lf.prod(tile=Tile(c, 0)) for c, li, lane, lf in lane_fifos],
                  bc.cons(tile=Tile(BCOL, 0))])
    module = Program(from_name(DEVICE, n_cols=NC), rt, workers=workers).resolve_program()
    compile_design(module, od, options=os.environ.get("ZN_AIECC", "--dynamic-objFifos").split())
    return module


if __name__ == "__main__":
    import argparse
    p = argparse.ArgumentParser()
    p.add_argument("out")
    p.add_argument("--shape", required=True, help="layers,d,ff,heads")
    p.add_argument("--vocab", type=int, default=6000)
    p.add_argument("--ctx", type=int, default=256)
    p.add_argument("--nb", type=int, default=4, help="tokens a pass (1..4; XDNA2: 1..8)")
    p.add_argument("--slots", type=int, default=7, help="cache slots (sequences): the prompt, 5 beams, a spare")
    p.add_argument("--cols", type=int, default=4, help="columns (XDNA2: 4, 6 or 8; heads a multiple)")
    p.add_argument("--no-build", action="store_true")
    o = p.parse_args()
    L, d, ff, H = (int(x) for x in o.shape.split(","))
    cfg = Cfg(L, d, ff, H, o.ctx, o.nb, o.slots, False, o.cols)
    os.makedirs(o.out, exist_ok=True)
    layout, size = cfg.blob_layout()
    with open(f"{o.out}/meta.txt", "w") as f:
        # read by the engine (zenz_npu_engine.cc)
        f.write(f"cols {cfg.NC}\ncpc {cfg.cpc}\nd {cfg.d}\nlayers {cfg.L}\nctx {cfg.ctx}\n"
                f"kv_floats {cfg.kv_floats()}\nkv_ptile_floats {cfg.kv_ptile_floats()}\n"
                f"kv_layer_floats {cfg.kv_layer_floats()}\nslots {cfg.NS}\nnb {cfg.NB}\nheads {cfg.H}\n"
                f"nxt {cfg.NXT}\nxf {cfg.xf()}\nlog_floats {cfg.LOG0 * cfg.OBJ + cfg.L * cfg.LOGL}\npiece {cfg.P}\n"
                f"io_floats {cfg.io_floats()}\nvocab {o.vocab}\nweights_bytes {size}\n")
    if not o.no_build:
        build(cfg, o.out)
    print("ok", size, cfg.kv_floats(), cfg.io_floats())
