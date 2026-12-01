#!/bin/bash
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

# Regenerates the prebuilt NPU files (prebuilt/), on a development machine
# with the NPU toolchain (npu_env.sh: XRT, and the IRON / mlir-aie
# virtualenv with Peano), and writes prebuilt/MANIFEST. Needed only when the
# design (zenz_npu.py, zenz_design.cc, zenz_kernels.h), the engine
# (zenz_npu_engine.cc, zenz_npu_api.h) or XRT changes.
#
#   regenerate.sh XDNA_SRC
#
# XDNA_SRC: an xdna-driver checkout (with its xrt submodule) built by its
# build.sh (build/Release): XRT's libraries are taken from its build, the
# driver shim patched (below).
#
# Installed layout (packaging/stage.sh): <lib>/mozc-zen/npu/ holds
# <generation>/<n_embd>x<n_layer>/ (final.xclbin, meta.txt, libzenz_npu.so,
# whose run path is $ORIGIN/../../xrt/lib) and xrt/lib/ (XRT finds its
# core and driver libraries in the lib directory next to libxrt_coreutil).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
XS=$(cd "${1:?usage: regenerate.sh XDNA_SRC}" && pwd)
OUT="$HERE/prebuilt"
source "$HERE/npu_env.sh"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

# The designs, per NPU generation and model shape (layers,d,ff,heads).
declare -A SHAPES=([512x6]=6,512,2048,8 [768x12]=12,768,3072,12)
for shape in "${!SHAPES[@]}"; do
  D="$WORK/xdna1/$shape"
  python3 "$HERE/zenz_npu.py" "$D" --shape "${SHAPES[$shape]}" > "$WORK/$shape.log" 2>&1 ||
    { tail -20 "$WORK/$shape.log"; exit 1; }
  ZENZ_NPU_RPATH='$ORIGIN/../../xrt/lib' "$HERE/build_engine.sh" "$D"
  mkdir -p "$OUT/xdna1/$shape"
  cp "$D/final.xclbin" "$D/meta.txt" "$OUT/xdna1/$shape/"
  install -m 644 "$D/libzenz_npu.so" "$OUT/xdna1/$shape/libzenz_npu.so"
  strip --strip-unneeded "$OUT/xdna1/$shape/libzenz_npu.so"
done

# XRT: its user-space libraries, the driver shim without MAP_LOCKED:
# prebuilt/xrt/xdna-no-map-locked.patch, applied here to the built shim
# (the one instruction it changes, `or $0x2001` -> `or $0x1` in
# shim_xdna::mmap_ptr's mapping, checked to occur once) so that no build
# environment for XRT (Boost etc.) is needed.
X="$XS/build/Release/bins/lib"
mkdir -p "$OUT/xrt/lib"
for f in libxrt_coreutil.so.2 libxrt_core.so.2 libxrt_driver_xdna.so.2; do
  install -m 644 "$(readlink -f "$X/$f")" "$OUT/xrt/lib/$f"
done
python3 - "$OUT/xrt/lib/libxrt_driver_xdna.so.2" <<'PY'
import sys
p = sys.argv[1]
b = open(p, "rb").read()
old, new = bytes.fromhex("4181c801200000"), bytes.fromhex("4181c801000000")
assert b.count(old) == 1, "the MAP_SHARED | MAP_LOCKED instruction is not there once"
open(p, "wb").write(b.replace(old, new))
PY
strip --strip-unneeded "$OUT"/xrt/lib/*.so.2

# The manifest: what made them, and their checksums.
{
  echo "# Prebuilt NPU files of Mozc Zen (zenz/npu/regenerate.sh)."
  echo "mlir-aie $(pip show mlir_aie 2>/dev/null | awk '/^Version/ {print $2}')"
  echo "llvm-aie (Peano) $(pip show llvm-aie 2>/dev/null | awk '/^Version/ {print $2}')"
  echo "xdna-driver $(git -C "$XS" rev-parse HEAD)"
  echo "xrt $(git -C "$XS/xrt" rev-parse HEAD)"
  echo "xrt patch xrt/xdna-no-map-locked.patch (applied to the built shim's instruction)"
  echo "design $(cd "$HERE" && cat zenz_npu.py zenz_design.cc zenz_kernels.h zenz_npu_engine.cc ../zenz_npu_api.h | sha256sum | cut -d' ' -f1)"
  echo "# sha256"
  (cd "$OUT" && find xdna1 xrt/lib -type f | sort | xargs sha256sum)
} > "$OUT/MANIFEST"
echo "prebuilt files written to $OUT"
