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

"""Pseudo-streaming cost: re-decode the growing utterance every STEP seconds."""
import io, sys, time
import numpy as np, pyarrow.parquet as pq, sherpa_onnx, soundfile as sf
PARQUET, MODEL_DIR, STEP, THREADS = sys.argv[1], sys.argv[2], float(sys.argv[3]), int(sys.argv[4])
rec = sherpa_onnx.OfflineRecognizer.from_transducer(
    encoder=f"{MODEL_DIR}/encoder-epoch-99-avg-1.int8.onnx", decoder=f"{MODEL_DIR}/decoder-epoch-99-avg-1.int8.onnx",
    joiner=f"{MODEL_DIR}/joiner-epoch-99-avg-1.int8.onnx", tokens=f"{MODEL_DIR}/tokens.txt",
    num_threads=THREADS, sample_rate=16000, feature_dim=80, decoding_method="greedy_search")
rows = pq.read_table(PARQUET).to_pylist()
# pick the longest utterances
picked = []
for r in rows[:300]:
    wav, sr = sf.read(io.BytesIO(r["audio"]["bytes"]), dtype="float32")
    picked.append((len(wav) / sr, wav, sr, r["transcription"]))
picked.sort(key=lambda x: -x[0])
for dur, wav, sr, ref in [picked[0], picked[len(picked) // 2]]:
    # resample once to 16k to avoid per-call resampling cost
    import math
    t = np.linspace(0, len(wav) - 1, int(len(wav) * 16000 / sr))
    w16 = np.interp(t, np.arange(len(wav)), wav).astype(np.float32)
    print(f"utterance {dur:.1f}s  ref={ref}")
    busy, steps, worst = 0.0, 0, 0.0
    n = len(w16)
    pos = STEP
    while pos < dur + 1e-9:
        seg = w16[: int(pos * 16000)]
        t0 = time.perf_counter()
        s = rec.create_stream(); s.accept_waveform(16000, seg); rec.decode_stream(s)
        dt = time.perf_counter() - t0
        busy += dt; steps += 1; worst = max(worst, dt)
        if steps % max(1, int(1.0 / STEP)) == 0 or pos + STEP > dur:
            print(f"  t={pos:5.1f}s decode={dt * 1000:5.0f}ms  partial={s.result.text}")
        pos += STEP
    print(f"  steps={steps} worst={worst * 1000:.0f}ms  CPU-busy={busy:.2f}s over {dur:.1f}s hold ({100 * busy / dur:.0f}% of {THREADS} threads)\n")
