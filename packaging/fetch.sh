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

# Fetch what a Mozc Zen package is built from into a cache directory, pinned
# and checked: bazelisk, the patched llama.cpp source, the Vulkan SDK, the
# sherpa-onnx static release and its C API header, and the models; with
# "models", the models only (the Windows installer).
#
#   packaging/fetch.sh CACHE_DIR [models]
set -euo pipefail
TOP=$(cd "$(dirname "$0")/.." && pwd)
C=${1:?usage: fetch.sh CACHE_DIR [models]}
ONLY=${2:-}
mkdir -p "$C/bin" "$C/models" "$C/src"

# get URL DEST SHA256: download unless DEST already has that hash.
get() {
  local url=$1 dest=$2 sum=$3
  if [ -s "$dest" ] && echo "$sum  $dest" | sha256sum -c --quiet - 2>/dev/null; then
    return
  fi
  mkdir -p "$(dirname "$dest")"
  curl -fsSL --retry 3 -o "$dest.part" "$url"
  if ! echo "$sum  $dest.part" | sha256sum -c --quiet -; then
    echo "checksum mismatch: $url" >&2
    exit 1
  fi
  mv "$dest.part" "$dest"
}

if [ "$ONLY" != models ]; then
# Bazel (the version itself comes from src/.bazeliskrc).
get https://github.com/bazelbuild/bazelisk/releases/download/v1.25.0/bazelisk-linux-amd64 \
  "$C/bin/bazelisk" fd8fdff418a1758887520fa42da7e6ae39aefc788cf5e7f7bb8db6934d279fc4
chmod +x "$C/bin/bazelisk"

# llama.cpp at a pinned commit, patched (zenz's pre-tokenizer, no CPU Vulkan
# devices). The applied patch is kept as .mozc-zen.patch: when ours changes,
# that one is reversed and ours applied (a source without the copy, patched
# before it was kept, is fetched again). stage.sh rebuilds llama.cpp when
# the patch changes.
LLAMA_COMMIT=a4e0ee7dbea56fd58769ba7604a5055f01fa766c
LLAMA_PATCH="$TOP/src/experiments/zenz/llama_zenz.patch"
L="$C/src/llama.cpp"
if [ ! -f "$L/.mozc-zen-$LLAMA_COMMIT" ] || [ ! -f "$L/.mozc-zen.patch" ]; then
  rm -rf "$L" "$L.git"
  git clone -q --filter=blob:none https://github.com/ggml-org/llama.cpp.git "$L.git"
  mkdir -p "$L"
  git -C "$L.git" archive "$LLAMA_COMMIT" | tar -x -C "$L"
  rm -rf "$L.git"
  touch "$L/.mozc-zen-$LLAMA_COMMIT"
fi
if ! cmp -s "$LLAMA_PATCH" "$L/.mozc-zen.patch"; then
  if [ -f "$L/.mozc-zen.patch" ]; then
    (cd "$L" && patch -s -R -p1 < .mozc-zen.patch && rm .mozc-zen.patch)
  fi
  (cd "$L" && patch -s -p1 < "$LLAMA_PATCH")
  cp "$LLAMA_PATCH" "$L/.mozc-zen.patch"
fi

# sherpa-onnx static release (linked into one library by stage.sh).
SHERPA_V=2.0.3
S="$C/src/sherpa-onnx-$SHERPA_V"
get "https://github.com/k2-fsa/sherpa-onnx/releases/download/v$SHERPA_V/sherpa-onnx-v$SHERPA_V-linux-x64-static-no-tts-lib.tar.bz2" \
  "$C/src/sherpa-onnx-$SHERPA_V.tar.bz2" b8aca5c2772f6234b65b25b8b034b9589db0d862444807431a996b368b0f00f8
if [ ! -d "$S/lib" ]; then
  rm -rf "$S" && mkdir -p "$S"
  tar -xjf "$C/src/sherpa-onnx-$SHERPA_V.tar.bz2" -C "$S" --strip-components=1
fi
get "https://raw.githubusercontent.com/k2-fsa/sherpa-onnx/v$SHERPA_V/sherpa-onnx/c-api/c-api.h" \
  "$S/include/sherpa-onnx/c-api/c-api.h" 1f738de63a206328253ff471edda96b011fa1bd6f2a028f82967a7761abc2edd

# The Vulkan SDK, for llama.cpp's Vulkan backend (glslc, the Vulkan and
# SPIR-V headers, the loader to link with); only what the build uses is
# unpacked.
VULKAN_V=1.4.363.1
VK="$C/src/vulkan-sdk-$VULKAN_V"
get "https://sdk.lunarg.com/sdk/download/$VULKAN_V/linux/vulkan_sdk.tar.xz" \
  "$C/src/vulkan_sdk-$VULKAN_V.tar.xz" b7867d8ca658563813af666f34b93db87f1b1c7d9d69d97e924c210c7ba33eb8
if [ ! -x "$VK/bin/glslc" ]; then
  rm -rf "$VK" && mkdir -p "$VK"
  tar -xJf "$C/src/vulkan_sdk-$VULKAN_V.tar.xz" -C "$VK" --strip-components=2 \
    "$VULKAN_V/x86_64/bin/glslc" "$VULKAN_V/x86_64/include/vulkan" \
    "$VULKAN_V/x86_64/include/vk_video" "$VULKAN_V/x86_64/include/spirv" \
    "$VULKAN_V/x86_64/lib/VulkanLoader" "$VULKAN_V/x86_64/share/cmake/SPIRV-Headers"
fi

fi

# Models.
HF=https://huggingface.co
get "$HF/Miwa-Keita/zenz-v3.2-small-gguf/resolve/main/ggml-model-Q5_K_M.gguf" \
  "$C/models/zenz-small.gguf" 29c223d4c23327b80fd13ebb5ab2555057a46317997d5da391584ffbef0db673
get "$HF/Miwa-Keita/zenz-v3.2-xsmall-gguf/resolve/main/ggml-model-Q5_K_M.gguf" \
  "$C/models/zenz-xsmall.gguf" 00c64b3d318045a708d0cad5434faccab10f5481a49e6362864551fd0995fa58
R="$HF/reazon-research/reazonspeech-k2-v2/resolve/main"
get "$R/encoder-epoch-99-avg-1.int8.onnx" "$C/models/reazon-k2/encoder-epoch-99-avg-1.int8.onnx" \
  2c7bd08a8a99f9ddd0d9e458456577b1f6279214e51426f114f9eced44c54e1d
get "$R/decoder-epoch-99-avg-1.int8.onnx" "$C/models/reazon-k2/decoder-epoch-99-avg-1.int8.onnx" \
  8f0bff94d38797b03b762634ed03211a8e303d06cc4603cdd0cf4199d6eb1485
get "$R/joiner-epoch-99-avg-1.int8.onnx" "$C/models/reazon-k2/joiner-epoch-99-avg-1.int8.onnx" \
  49cc7ea1d3d35a40a27442db5e89996da64bf0e683a903dce76e99e57a12e4de
get "$R/tokens.txt" "$C/models/reazon-k2/tokens.txt" \
  2c3ac659818a48a0c04010e0593bbc4d7c8a24a054340b01131499c05fd52def
get https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/silero_vad.onnx \
  "$C/models/silero_vad.onnx" 9e2449e1087496d8d4caba907f23e0bd3f78d91fa552479bb9c23ac09cbb1fd6
echo "fetched into $C"
