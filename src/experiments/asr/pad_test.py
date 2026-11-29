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

import io, sys, time, unicodedata
import numpy as np, pyarrow.parquet as pq, sherpa_onnx, soundfile as sf
PARQUET, MODEL_DIR, N = sys.argv[1], sys.argv[2], int(sys.argv[3])
rec = sherpa_onnx.OfflineRecognizer.from_transducer(
    encoder=f"{MODEL_DIR}/encoder-epoch-99-avg-1.int8.onnx", decoder=f"{MODEL_DIR}/decoder-epoch-99-avg-1.int8.onnx",
    joiner=f"{MODEL_DIR}/joiner-epoch-99-avg-1.int8.onnx", tokens=f"{MODEL_DIR}/tokens.txt",
    num_threads=4, sample_rate=16000, feature_dim=80, decoding_method="greedy_search")
def dec(x):
    s = rec.create_stream(); s.accept_waveform(16000, x); rec.decode_stream(s); return s.result.text
def norm(s): return "".join(c for c in unicodedata.normalize("NFKC", s) if not unicodedata.category(c).startswith(("P", "Z")))
def lev(a, b):
    d = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        prev, d[0] = d[0], i
        for j, cb in enumerate(b, 1):
            prev, d[j] = d[j], min(d[j] + 1, d[j - 1] + 1, prev + (ca != cb))
    return d[len(b)]
rows = pq.read_table(PARQUET).to_pylist()[:N]
res = {}
for r in rows:
    wav, sr = sf.read(io.BytesIO(r["audio"]["bytes"]), dtype="float32")
    t = np.linspace(0, len(wav) - 1, int(len(wav) * 16000 / sr))
    w = np.interp(t, np.arange(len(wav)), wav).astype(np.float32)
    ref = norm(r["transcription"])
    for pad in (0.0, 0.3, 0.6):
        z = np.zeros(int(pad * 16000), np.float32)
        hyp = norm(dec(np.concatenate([z, w, z])))
        e = lev(ref, hyp)
        a = res.setdefault(pad, [0, 0, 0])
        a[0] += e; a[1] += len(ref)
        # head drop: first 2 ref chars missing from hyp start region
        a[2] += ref[:2] not in hyp[:6]
for pad, (e, n, hd) in res.items():
    print(f"pad={pad:.1f}s  CER={100 * e / n:.2f}%  head-drop={hd}/{N}")
