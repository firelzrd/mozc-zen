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

# sherpa-onnx for voice input, under $MOZC_LIVE_EXP/third_party/sherpa-onnx-<v>:
#   include/sherpa-onnx/c-api/c-api.h   (for --repo_env=MOZC_SHERPA_PREFIX=...)
#   libsherpa-onnx-mozczen.so          (loaded at run time)
# The library is linked from the release's static libraries and exports only
# the C API (SherpaOnnx*): ONNX Runtime bundles its own abseil and protobuf,
# which must not meet Mozc's.
set -euo pipefail
V=${SHERPA_ONNX_VERSION:-2.0.3}
W=${MOZC_LIVE_EXP:-$HOME/.cache/mozc-live-exp}
D="$W/third_party/sherpa-onnx-$V"
N="sherpa-onnx-v$V-linux-x64-static-no-tts-lib"
mkdir -p "$D/include/sherpa-onnx/c-api"
if [ ! -d "$D/$N/lib" ]; then
  curl -sSL "https://github.com/k2-fsa/sherpa-onnx/releases/download/v$V/$N.tar.bz2" |
    tar -xj -C "$D"
fi
[ -s "$D/include/sherpa-onnx/c-api/c-api.h" ] ||
  curl -sSL -o "$D/include/sherpa-onnx/c-api/c-api.h" \
    "https://raw.githubusercontent.com/k2-fsa/sherpa-onnx/v$V/sherpa-onnx/c-api/c-api.h"
# Licenses of what the library contains, for the packages. ONNX Runtime's
# (with its ThirdPartyNotices) come from its PyPI wheel of the same minor
# version (the static library has none; 1.28.2 is a patch release of 1.28).
ORT_V=1.28.0
mkdir -p "$D/licenses"
[ -s "$D/licenses/sherpa-onnx-LICENSE" ] || curl -sSL -o "$D/licenses/sherpa-onnx-LICENSE" \
  "https://raw.githubusercontent.com/k2-fsa/sherpa-onnx/v$V/LICENSE"
if [ ! -s "$D/licenses/onnxruntime-ThirdPartyNotices.txt" ] ||
   [ "$(wc -c < "$D/licenses/onnxruntime-ThirdPartyNotices.txt")" -lt 1000 ]; then
  WHL=$(curl -s "https://pypi.org/pypi/onnxruntime/$ORT_V/json" | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
print(next(u["url"] for u in d["urls"]
           if "manylinux" in u["filename"] and "x86_64" in u["filename"]))')
  T=$(mktemp -d)
  curl -sSL -o "$T/ort.whl" "$WHL"
  unzip -q -o -j "$T/ort.whl" onnxruntime/LICENSE onnxruntime/ThirdPartyNotices.txt -d "$T"
  mv "$T/LICENSE" "$D/licenses/onnxruntime-LICENSE"
  mv "$T/ThirdPartyNotices.txt" "$D/licenses/onnxruntime-ThirdPartyNotices.txt"
  rm -rf "$T"
fi
L="$D/$N/lib"
printf '{\n  global: SherpaOnnx*;\n  local: *;\n};\n' > "$D/exports.map"
mapfile -t ARCHIVES < <(ls "$L"/*.a | grep -vE 'c-api|cxx-api|portaudio')
/usr/bin/gcc -shared -fPIC -o "$D/libsherpa-onnx-mozczen.so" \
  -Wl,--version-script="$D/exports.map" -Wl,--no-undefined -Wl,-Bsymbolic \
  -Wl,--gc-sections \
  -Wl,--whole-archive "$L/libsherpa-onnx-c-api.a" -Wl,--no-whole-archive \
  -Wl,--start-group "${ARCHIVES[@]}" -Wl,--end-group \
  -lstdc++ -lpthread -ldl -lm
strip --strip-unneeded "$D/libsherpa-onnx-mozczen.so"
if nm -D --defined-only "$D/libsherpa-onnx-mozczen.so" | grep -qv ' SherpaOnnx'; then
  echo "unexpected exported symbols" >&2
  exit 1
fi
echo "$D"
