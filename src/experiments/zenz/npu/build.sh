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

# Builds against a llama.cpp prefix with run-time loaded backends
# (packaging/stage.sh's llama-dl-prefix): OUT/npu_pack_main, and the NPU
# fallback test with its fake engine (OUT/npu_fallback_test,
# OUT/fake/libzenz_npu.so).
#   build.sh LLAMA_PREFIX OUT
#   OUT/npu_fallback_test MODEL.gguf OUT/fake
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/../../.." && pwd)
P=${1:?usage: build.sh LLAMA_PREFIX OUT}
OUT=${2:?usage: build.sh LLAMA_PREFIX OUT}
B="$HERE/../bench"
mkdir -p "$OUT/fake"
g++ -O2 -std=c++20 -I"$SRC" -I"$P/include" "$HERE/npu_pack_main.cc" "$SRC/zenz/npu_pack.cc" \
  "$SRC/zenz/npu_weights.cc" -L"$P/lib" -lggml-base -Wl,-rpath,"$P/lib" -o "$OUT/npu_pack_main"
g++ -O2 -std=c++20 -shared -fPIC -fvisibility=hidden -I"$SRC" "$HERE/fake_npu.cc" \
  -o "$OUT/fake/libzenz_npu.so"
g++ -O2 -std=c++20 -DMOZC_HAVE_LLAMA -DMOZC_LLAMA_BACKEND_DL -I"$B/shim" -I"$SRC" -I"$P/include" \
  "$SRC/zenz/zenz_model.cc" "$SRC/zenz/cpu_variant.cc" "$SRC/zenz/zenz_limits.cc" "$SRC/zenz/npu_pack.cc" \
  "$SRC/zenz/gpu_device.cc" "$SRC/zenz/reading_alignment.cc" \
  "$SRC/zenz/npu_weights.cc" "$HERE/npu_fallback_test.cc" -L"$P/lib" -lllama -lggml -lggml-base \
  -Wl,-rpath,"$P/lib" -lpthread -ldl -lm -o "$OUT/npu_fallback_test"
