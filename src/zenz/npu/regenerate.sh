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
# driver shim rebuilt with the patch (below).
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

# The designs, per NPU generation and model shape (layers,d,ff,heads):
# XDNA1 (npu1, Phoenix / Hawk Point) on its 4 columns, XDNA2 (npu2, Strix
# and later) on as many as the model's heads allow (one or two cores a
# column: 8 for zenz-xsmall, 6 for zenz-small).
DESIGNS=(
  "xdna1 npu 512x6 6,512,2048,8 4"
  "xdna1 npu 768x12 12,768,3072,12 4"
  "xdna2 npu2 512x6 6,512,2048,8 8"
  "xdna2 npu2 768x12 12,768,3072,12 6"
)
for design in "${DESIGNS[@]}"; do
  read -r gen dev shape dims cols <<< "$design"
  D="$WORK/$gen/$shape"
  NPU_DEV=$dev python3 "$HERE/zenz_npu.py" "$D" --shape "$dims" --cols "$cols" \
    > "$WORK/$gen-$shape.log" 2>&1 || { tail -20 "$WORK/$gen-$shape.log"; exit 1; }
  ZENZ_NPU_RPATH='$ORIGIN/../../xrt/lib' "$HERE/build_engine.sh" "$D"
  mkdir -p "$OUT/$gen/$shape"
  cp "$D/final.xclbin" "$D/meta.txt" "$OUT/$gen/$shape/"
  install -m 644 "$D/libzenz_npu.so" "$OUT/$gen/$shape/libzenz_npu.so"
  strip --strip-unneeded "$OUT/$gen/$shape/libzenz_npu.so"
done

# XRT: its user-space libraries, and the driver shim rebuilt with
# prebuilt/xrt/xdna-no-map-locked.patch (its buffer mappings without
# MAP_LOCKED): buffer.cpp compiled again with the build's own command in
# the image of xrt-build.Dockerfile (mozc-zen-xrtbuild:ubuntu22.04: the
# Boost and libdrm headers), the shim
# linked with its other objects, and the build tree's run path removed as
# CMake's install does (without the patch, this gives the installed shim
# byte for byte).
X="$XS/build/Release/bins/lib"
mkdir -p "$OUT/xrt/lib"
for f in libxrt_coreutil.so.2 libxrt_core.so.2; do
  install -m 644 "$(readlink -f "$X/$f")" "$OUT/xrt/lib/$f"
done
cp "$OUT/xrt/xdna-no-map-locked.patch" "$HERE/xrt_shim_build.py" "$WORK/"
(cd "$XS" && git apply "$WORK/xdna-no-map-locked.patch")
docker run --rm -v "$XS:/src" -v "$WORK:/out" \
  --user "$(id -u):$(id -g)" mozc-zen-xrtbuild:ubuntu22.04 \
  python3 /out/xrt_shim_build.py /out/libxrt_driver_xdna.so.2 ||
  { (cd "$XS" && git apply -R "$WORK/xdna-no-map-locked.patch"); exit 1; }
(cd "$XS" && git apply -R "$WORK/xdna-no-map-locked.patch")
python3 "$HERE/norunpath.py" "$WORK/libxrt_driver_xdna.so.2"
install -m 644 "$WORK/libxrt_driver_xdna.so.2" "$OUT/xrt/lib/libxrt_driver_xdna.so.2"
strip --strip-unneeded "$OUT"/xrt/lib/*.so.2

# The manifest: what made them, and their checksums.
{
  echo "# Prebuilt NPU files of Mozc Zen (zenz/npu/regenerate.sh)."
  echo "mlir-aie $(pip show mlir_aie 2>/dev/null | awk '/^Version/ {print $2}')"
  echo "llvm-aie (Peano) $(pip show llvm-aie 2>/dev/null | awk '/^Version/ {print $2}')"
  echo "xdna-driver $(git -C "$XS" rev-parse HEAD)"
  echo "xrt $(git -C "$XS/xrt" rev-parse HEAD)"
  echo "xrt patch xrt/xdna-no-map-locked.patch (driver shim rebuilt: g++ $(docker run --rm mozc-zen-xrtbuild:ubuntu22.04 c++ -dumpfullversion), $(docker run --rm mozc-zen-xrtbuild:ubuntu22.04 dpkg-query -W -f '${Package} ${Version}' libboost1.74-dev), $(docker run --rm mozc-zen-xrtbuild:ubuntu22.04 dpkg-query -W -f '${Package} ${Version}' libdrm-dev))"
  echo "design $(cd "$HERE" && cat zenz_npu.py zenz_design.cc zenz_kernels.h zenz_npu_engine.cc ../zenz_npu_api.h | sha256sum | cut -d' ' -f1)"
  echo "# sha256"
  (cd "$OUT" && find xdna1 xdna2 xrt/lib -type f | sort | xargs sha256sum)
} > "$OUT/MANIFEST"
echo "prebuilt files written to $OUT"
