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

"""Experiment E: ReazonSpeech k2 (sherpa-onnx, CPU) latency and CER on JSUT.

Latency here = time from "key released" (whole utterance available) to text,
i.e. offline decode of the full utterance.
"""
import io
import sys
import time
import unicodedata

import numpy as np
import pyarrow.parquet as pq
import sherpa_onnx
import soundfile as sf

PARQUET, MODEL_DIR, N, THREADS = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])


def norm(s):
    s = unicodedata.normalize("NFKC", s)
    return "".join(c for c in s if not unicodedata.category(c).startswith(("P", "Z")))


def cer(ref, hyp):
    r, h = norm(ref), norm(hyp)
    d = list(range(len(h) + 1))
    for i, rc in enumerate(r, 1):
        prev, d[0] = d[0], i
        for j, hc in enumerate(h, 1):
            prev, d[j] = d[j], min(d[j] + 1, d[j - 1] + 1, prev + (rc != hc))
    return d[len(h)], len(r)


t0 = time.perf_counter()
rec = sherpa_onnx.OfflineRecognizer.from_transducer(
    encoder=f"{MODEL_DIR}/encoder-epoch-99-avg-1.int8.onnx",
    decoder=f"{MODEL_DIR}/decoder-epoch-99-avg-1.int8.onnx",
    joiner=f"{MODEL_DIR}/joiner-epoch-99-avg-1.int8.onnx",
    tokens=f"{MODEL_DIR}/tokens.txt",
    num_threads=THREADS,
    sample_rate=16000,
    feature_dim=80,
    decoding_method="greedy_search",
)
print(f"load {1000 * (time.perf_counter() - t0):.0f}ms threads={THREADS}")

table = pq.read_table(PARQUET)
cols = table.column_names
audio_col = "audio" if "audio" in cols else cols[0]
text_col = next(c for c in ("transcription", "sentence", "text") if c in cols)
rows = table.slice(0, N).to_pylist()

tot_err = tot_len = 0
tot_audio = tot_dec = 0.0
lat = []
for i, row in enumerate(rows):
    a = row[audio_col]
    wav, sr = sf.read(io.BytesIO(a["bytes"]), dtype="float32")
    if wav.ndim > 1:
        wav = wav.mean(axis=1)
    dur = len(wav) / sr
    t = time.perf_counter()
    s = rec.create_stream()
    s.accept_waveform(sr, wav)
    rec.decode_stream(s)
    hyp = s.result.text
    dt = time.perf_counter() - t
    e, n = cer(row[text_col], hyp)
    tot_err += e; tot_len += n; tot_audio += dur; tot_dec += dt; lat.append(dt * 1000)
    if i < 8 or e > 0.15 * n:
        print(f"{i:3d} {dur:4.1f}s {dt * 1000:5.0f}ms cer={e}/{n}\n    ref={row[text_col]}\n    hyp={hyp}")

lat.sort()
print(f"N={len(rows)} audio={tot_audio:.0f}s RTF={tot_dec / tot_audio:.3f} "
      f"latency p50={lat[len(lat) // 2]:.0f}ms p90={lat[int(len(lat) * 0.9)]:.0f}ms max={lat[-1]:.0f}ms "
      f"CER={100 * tot_err / tot_len:.2f}%")
