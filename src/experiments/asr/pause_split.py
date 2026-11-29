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

"""Split a held utterance at short pauses; finalize each chunk, re-decode only the last one."""
import io, sys, time
import numpy as np, pyarrow.parquet as pq, sherpa_onnx, soundfile as sf
PARQUET, MODEL_DIR = sys.argv[1], sys.argv[2]
rec = sherpa_onnx.OfflineRecognizer.from_transducer(
    encoder=f"{MODEL_DIR}/encoder-epoch-99-avg-1.int8.onnx", decoder=f"{MODEL_DIR}/decoder-epoch-99-avg-1.int8.onnx",
    joiner=f"{MODEL_DIR}/joiner-epoch-99-avg-1.int8.onnx", tokens=f"{MODEL_DIR}/tokens.txt",
    num_threads=4, sample_rate=16000, feature_dim=80, decoding_method="greedy_search")
def dec(x):
    s = rec.create_stream(); s.accept_waveform(16000, x); rec.decode_stream(s); return s.result.text
rows = pq.read_table(PARQUET).to_pylist()[:300]
data = []
for r in rows:
    wav, sr = sf.read(io.BytesIO(r["audio"]["bytes"]), dtype="float32")
    t = np.linspace(0, len(wav) - 1, int(len(wav) * 16000 / sr))
    data.append((np.interp(t, np.arange(len(wav)), wav).astype(np.float32), r["transcription"]))
data.sort(key=lambda x: -len(x[0]))
FR = 320  # 20 ms
def chunks(w, min_sil=0.20, min_chunk=1.0):
    e = np.array([np.sqrt(np.mean(w[i:i + FR] ** 2)) for i in range(0, len(w) - FR, FR)])
    thr = max(np.percentile(e, 20) * 3, 1e-4)
    cuts, run, last = [], 0, 0
    for i, v in enumerate(e):
        run = run + 1 if v < thr else 0
        pos = (i - run // 2) * FR
        if run * 0.02 >= min_sil and (pos - last) / 16000 >= min_chunk:
            cuts.append(pos); last = pos; run = -10**9  # one cut per pause
        if v >= thr and run < 0: run = 0
    return [w[a:b] for a, b in zip([0] + cuts, cuts + [len(w)])]
for w, ref in data[:6]:
    full = dec(w)
    cs = chunks(w)
    t0 = time.perf_counter(); parts = [dec(c) for c in cs]; dt = time.perf_counter() - t0
    print(f"{len(w)/16000:4.1f}s chunks={len(cs)} ({', '.join(f'{len(c)/16000:.1f}' for c in cs)}s)\n  ref : {ref}\n  full: {full}\n  split: {'|'.join(parts)}  [{dt*1000:.0f}ms total]")
