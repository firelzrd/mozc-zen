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

# build_engine.sh DIR: DIR/libzenz_npu.so, the NPU engine for the design in
# DIR (zenz_npu.py's output: txn.cpp, final.xclbin, meta.txt).
# It finds XRT through its run path: the unpacked XRT under NPU_BUILD, or
# $ZENZ_NPU_RPATH (the installed engines: '$ORIGIN/../../xrt/lib').
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
B=${NPU_BUILD:-$HOME/.cache/mozc-zen-build}
X=$B/xrt/opt/xilinx/xrt
A=$(ls -d "$B"/npu-venv/lib/python3*/site-packages/mlir_aie/include | head -1)
D=$(cd "${1:?usage: build_engine.sh DIR}" && pwd)
g++ -O2 -std=c++17 -shared -fPIC -fvisibility=hidden -I"$X/include" -I"$A" -I"$HERE" \
  -I"$HERE/../.." -DTXN_CPP="\"$D/txn.cpp\"" "$HERE/zenz_npu_engine.cc" -L"$X/lib" -lxrt_coreutil \
  -Wl,-rpath,"${ZENZ_NPU_RPATH:-$X/lib}" -o "$D/libzenz_npu.so"
