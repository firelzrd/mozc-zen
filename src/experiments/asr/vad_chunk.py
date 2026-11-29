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


# Voice input with Silero VAD: decode each speech segment (with padding) once
# instead of the whole recording; CER against JSUT, single sentences and
# three sentences joined with pauses (long push-to-talk utterances).
#   vad_chunk.py PARQUET REAZON_DIR SILERO_ONNX [N]
import io, sys, time, unicodedata
import numpy as np, pyarrow.parquet as pq, sherpa_onnx, soundfile as sf

PARQUET, MODEL_DIR, VAD = sys.argv[1:4]
N = int(sys.argv[4]) if len(sys.argv) > 4 else 150
SR = 16000
rec = sherpa_onnx.OfflineRecognizer.from_transducer(
    encoder=f"{MODEL_DIR}/encoder-epoch-99-avg-1.int8.onnx",
    decoder=f"{MODEL_DIR}/decoder-epoch-99-avg-1.int8.onnx",
    joiner=f"{MODEL_DIR}/joiner-epoch-99-avg-1.int8.onnx",
    tokens=f"{MODEL_DIR}/tokens.txt", num_threads=4, sample_rate=SR,
    feature_dim=80, decoding_method="greedy_search")
PAD = np.zeros(int(0.3 * SR), np.float32)

def dec(x):
    s = rec.create_stream(); s.accept_waveform(SR, np.concatenate([PAD, x, PAD]))
    rec.decode_stream(s); return s.result.text

def segments(w, min_sil, margin):
    cfg = sherpa_onnx.VadModelConfig()
    cfg.silero_vad.model = VAD
    cfg.silero_vad.min_silence_duration = min_sil
    cfg.silero_vad.min_speech_duration = 0.1
    cfg.silero_vad.threshold = 0.5
    cfg.sample_rate = SR
    vad = sherpa_onnx.VoiceActivityDetector(cfg, buffer_size_in_seconds=60)
    segs = []
    for i in range(0, len(w), 320):  # 20 ms reads, as the microphone gives
        vad.accept_waveform(w[i:i + 320])
        while not vad.empty():
            segs.append((vad.front.start, vad.front.start + len(vad.front.samples))); vad.pop()
    vad.flush()
    while not vad.empty():
        segs.append((vad.front.start, vad.front.start + len(vad.front.samples))); vad.pop()
    if margin is None:  # cut in the middle of each pause, keep everything
        if not segs: return []
        cuts = [(b0 + a1) // 2 for (_, b0), (a1, _) in zip(segs, segs[1:])]
        return list(zip([0] + cuts, cuts + [len(w)]))
    out, last = [], 0
    m = int(margin * SR)
    for a, b in segs:  # widen, without overlapping the previous piece
        a, b = max(last, a - m), min(len(w), b + m)
        out.append((a, b)); last = b
    return out

def norm(s):
    return ''.join(c for c in unicodedata.normalize('NFKC', s) if c not in '、。，．,.!?！？「」 　')

def ed(a, b):
    d = list(range(len(b) + 1))
    for i, x in enumerate(a, 1):
        p, d[0] = d[0], i
        for j, y in enumerate(b, 1): p, d[j] = d[j], min(d[j] + 1, d[j - 1] + 1, p + (x != y))
    return d[-1]

rows = pq.read_table(PARQUET).to_pylist()[:N]
data = []
for r in rows:
    wav, sr = sf.read(io.BytesIO(r["audio"]["bytes"]), dtype="float32")
    t = np.linspace(0, len(wav) - 1, int(len(wav) * SR / sr))
    data.append((np.interp(t, np.arange(len(wav)), wav).astype(np.float32), r["transcription"]))
gap = np.zeros(int(0.5 * SR), np.float32)
longs = [(np.concatenate([data[i][0], gap, data[i + 1][0], gap, data[i + 2][0]]),
          data[i][1] + data[i + 1][1] + data[i + 2][1]) for i in range(0, N - 2, 3)]
for name, items in (("single", data), ("3 joined", longs)):
    E = T = 0
    for w, ref in items:
        E += ed(norm(ref), norm(dec(w))); T += len(norm(ref))
    print(f"{name:8s} whole: CER {100 * E / T:.2f}%  n={len(items)}")
    for min_sil, margin in ((0.4, 0.3), (0.25, None), (0.4, None), (0.6, None)):
        E = T = nseg = 0; t0 = time.perf_counter()
        for w, ref in items:
            segs = segments(w, min_sil, margin); nseg += len(segs)
            hyp = ''.join(dec(w[a:b]) for a, b in segs)
            E += ed(norm(ref), norm(hyp)); T += len(norm(ref))
        print(f"{name:8s} vad min_sil={min_sil} {'mid-pause cut' if margin is None else f'margin={margin}'}: CER {100 * E / T:.2f}%"
              f"  segments/item {nseg / len(items):.2f}")
