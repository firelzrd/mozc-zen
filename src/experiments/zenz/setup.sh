#!/bin/bash
# Copyright 2010-2021, Google Inc.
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
#     * Neither the name of Google Inc. nor the names of its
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

# Build the zenz experiment tools and fetch the models into $MOZC_LIVE_EXP.
#
# llama.cpp does not know zenz's pre-tokenizer name, so a pinned llama.cpp is
# copied and patched (llama_zenz.patch) instead of using a system build.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
W=${MOZC_LIVE_EXP:-$HOME/.cache/mozc-live-exp}
LLAMA_REPO=${LLAMA_REPO:-https://github.com/ggml-org/llama.cpp.git}
LLAMA_COMMIT=a4e0ee7dbea56fd58769ba7604a5055f01fa766c
HF=https://huggingface.co/Miwa-Keita
mkdir -p "$W/bin" "$W/models/xsmall" "$W/models/small"

# 1. Patched llama.cpp.
L="$W/llama-zenz"
if [ ! -f "$L/CMakeLists.txt" ]; then
  T=$(mktemp -d)
  git clone -q --filter=blob:none "$LLAMA_REPO" "$T/llama.cpp"
  git -C "$T/llama.cpp" archive "$LLAMA_COMMIT" | (mkdir -p "$L" && tar -x -C "$L")
  rm -rf "$T"
  (cd "$L" && patch -p1 < "$HERE/llama_zenz.patch")
fi
if [ ! -f "$L/build/bin/libllama.so" ]; then
  rm -rf "$L/build"
  CC=/usr/bin/gcc CXX=/usr/bin/g++ cmake -S "$L" -B "$L/build" -DGGML_NATIVE=ON \
    -DLLAMA_CURL=OFF -DLLAMA_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Release > /dev/null
  cmake --build "$L/build" -j"$(nproc)" --target llama > /dev/null
fi

# 2. Experiment tools.
for t in zenz_exp zenz_beam tokdump; do
  g++ -O2 -std=c++17 "$HERE/$t.cc" -I"$L/include" -I"$L/ggml/include" \
    -L"$L/build/bin" -lllama -lggml -lggml-base -Wl,-rpath,"$L/build/bin" \
    -o "$W/bin/$t"
done

# 3. Models (zenz: CC-BY-SA 4.0).
get() { [ -s "$2" ] || curl -sSL -o "$2" "$1"; }
get "$HF/zenz-v3.2-xsmall-gguf/resolve/main/ggml-model-Q5_K_M.gguf" \
  "$W/models/xsmall/zenz-v3.2-xsmall-Q5_K_M.gguf"
get "$HF/zenz-v3.2-small-gguf/resolve/main/ggml-model-Q5_K_M.gguf" \
  "$W/models/small/zenz-v3.2-small-Q5_K_M.gguf"
if [ ! -s "$W/models/zenz-v2.5-medium-q8_0.gguf" ]; then
  H="$W/models/medium-hf"
  mkdir -p "$H"
  for f in config.json generation_config.json merges.txt special_tokens_map.json \
           tokenizer_config.json vocab.json model.safetensors; do
    get "$HF/zenz-v2.5-medium/resolve/main/$f" "$H/$f"
  done
  (cd "$L" && PYTHONPATH=gguf-py python3 convert_hf_to_gguf.py "$H" --outtype q8_0 \
     --outfile "$W/models/zenz-v2.5-medium-q8_0.gguf")
  rm -rf "$H"
fi
echo "zenz tools in $W/bin, models in $W/models"
