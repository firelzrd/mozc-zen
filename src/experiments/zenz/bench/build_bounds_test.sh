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

# Builds zenz_bounds_test (zenz/zenz_model.cc's limits on a real model)
# against a llama.cpp prefix with run-time loaded backends, as build.sh.
#   build_bounds_test.sh LLAMA_PREFIX OUT
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/../../.." && pwd)
P=${1:?usage: build_bounds_test.sh LLAMA_PREFIX OUT}
OUT=${2:?usage: build_bounds_test.sh LLAMA_PREFIX OUT}
g++ -O2 -std=c++20 -DMOZC_HAVE_LLAMA -DMOZC_LLAMA_BACKEND_DL -I"$HERE/shim" \
  -I"$SRC" -I"$P/include" "$SRC/zenz/zenz_model.cc" "$SRC/zenz/cpu_variant.cc" \
  "$SRC/zenz/zenz_limits.cc" "$SRC/zenz/gpu_device.cc" \
  "$SRC/zenz/reading_alignment.cc" "$SRC/zenz/npu_pack.cc" "$SRC/zenz/npu_weights.cc" \
  "$SRC/zenz/cpu_load.cc" "$SRC/zenz/learned_bias.cc" "$SRC/zenz/npu_device.cc" \
  "$SRC/zenz/learning_policy.cc" "$SRC/zen/form/form_layer.cc" \
  "$HERE/zenz_bounds_test.cc" -L"$P/lib" -lllama -lggml \
  -lggml-base -Wl,-rpath,"$P/lib" -lpthread -ldl -lm -o "$OUT"
