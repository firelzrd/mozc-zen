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

# Python env, ReazonSpeech k2 (int8) model, Silero VAD and a JSUT test shard
# for the ASR experiments, all under $MOZC_LIVE_EXP.
set -euo pipefail
W=${MOZC_LIVE_EXP:-$HOME/.cache/mozc-live-exp}
M="$W/models/reazon-k2"
mkdir -p "$M" "$W/data"
[ -x "$W/asr-venv/bin/python" ] || uv venv -q "$W/asr-venv" --python 3.12
uv pip install -q --python "$W/asr-venv/bin/python" sherpa-onnx soundfile pyarrow numpy
R=https://huggingface.co/reazon-research/reazonspeech-k2-v2/resolve/main
for f in encoder-epoch-99-avg-1.int8.onnx decoder-epoch-99-avg-1.int8.onnx \
         joiner-epoch-99-avg-1.int8.onnx tokens.txt; do
  [ -s "$M/$f" ] || curl -sSL -o "$M/$f" "$R/$f"
done
V="$W/models/silero-vad/silero_vad.onnx"  # MIT, snakers4/silero-vad
[ -s "$V" ] || { mkdir -p "$(dirname "$V")" && curl -sSL -o "$V" \
  https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/silero_vad.onnx; }
[ -s "$(dirname "$V")/LICENSE" ] || curl -sSL -o "$(dirname "$V")/LICENSE" \
  https://raw.githubusercontent.com/snakers4/silero-vad/master/LICENSE
P="$W/data/jsut-test-0.parquet"
[ -s "$P" ] || curl -sSL -o "$P" \
  https://huggingface.co/datasets/japanese-asr/ja_asr.jsut_basic5000/resolve/main/data/test-00000-of-00004.parquet
echo "run e.g.: $W/asr-venv/bin/python -I bench_reazon.py $P $M 100 4"
