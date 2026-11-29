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

"""Evaluate Mozc and zenz models on AJIMEE-Bench (JWTD_v2/v1).

Metrics (per AJIMEE utils.py): acc@1 (top1 in expected_output), MinCER;
plus top5 coverage (any expected in the first 5 candidates).
"""
import json
import os
import re
import subprocess
import time

import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import paths  # noqa: E402
ITEMS = json.load(open(paths.AJIMEE))
MOZC = paths.MOZC_EVAL
MOZC_DATA = paths.MOZC_DATA
BEAM = paths.BEAM
MODELS = paths.ZENZ
OUT = paths.RESULTS
os.makedirs(OUT, exist_ok=True)


def kata2hira(s):
    return "".join(chr(ord(c) - 0x60) if "ァ" <= c <= "ヶ" else c for c in s)


def lev(a, b):
    d = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        prev, d[0] = d[0], i
        for j, cb in enumerate(b, 1):
            prev, d[j] = d[j], min(d[j] + 1, d[j - 1] + 1, prev + (ca != cb))
    return d[len(b)]


def score(name, preds):
    acc1 = top5 = 0
    cer = 0.0
    rows = []
    for it in ITEMS:
        cands = preds.get(it["index"], [])
        top1 = cands[0] if cands else ""
        refs = it["expected_output"]
        ok1 = top1 in refs
        ok5 = any(c in refs for c in cands[:5])
        acc1 += ok1
        top5 += ok5
        cer += min(lev(r, top1) / len(r) for r in refs)
        rows.append({"index": it["index"], "ctx": it["context_text"], "ok1": ok1, "ok5": ok5,
                     "top1": top1, "refs": refs, "cands": cands[:5]})
    n = len(ITEMS)
    json.dump(rows, open(os.path.join(OUT, f"{name}.json"), "w"), ensure_ascii=False, indent=1)
    by = {}
    for r in rows:
        k = "ctx" if r["ctx"] else "noctx"
        a = by.setdefault(k, [0, 0, 0])
        a[0] += r["ok1"]; a[1] += r["ok5"]; a[2] += 1
    sub = "  ".join(f"{k}: acc@1 {a[0] / a[2]:.1%} top5 {a[1] / a[2]:.1%} (n={a[2]})" for k, a in sorted(by.items()))
    return f"{name:18s} acc@1 {acc1 / n:6.1%}  top5 {top5 / n:6.1%}  MinCER {cer / n:.4f}   [{sub}]"


def run_mozc(extra=()):
    inp = "".join(f"{it['index']}\t{it['context_text']}\t{kata2hira(it['input'])}\n" for it in ITEMS)
    t = time.perf_counter()
    p = subprocess.run([MOZC, f"--data_file={MOZC_DATA}", "--data_type=oss", "--k=10", *extra],
                       input=inp, capture_output=True, text=True)
    dt = time.perf_counter() - t
    preds = {}
    for line in p.stdout.splitlines():
        i, _, cands = line.split("\t")
        preds[i] = [c for c in cands.split("|") if c]
    timing = [l for l in p.stderr.splitlines() if "avg" in l]
    return preds, f"{timing[-1] if timing else ''} (wall {dt:.1f}s)"


def run_zenz(path, env, beam=5):
    inp = "".join(f"{it['context_text']}\t\t{kata2hira(it['input'])}\n" for it in ITEMS)
    t = time.perf_counter()
    p = subprocess.run([BEAM, path, str(beam), "8"], input=inp, capture_output=True, text=True, errors="replace",
                       env={**os.environ, **env})
    dt = time.perf_counter() - t
    preds, cur, ms = {}, None, []
    order = iter(ITEMS)
    for line in p.stdout.splitlines():
        if line.startswith("== "):
            cur = next(order)["index"]
            preds[cur] = []
            m = re.search(r"(\d+)ms$", line)
            if m:
                ms.append(int(m.group(1)))
        elif cur is not None and line.startswith("  "):
            parts = line.strip().split(" ", 2)
            if len(parts) == 3:
                preds[cur].append(parts[2])
    ms.sort()
    return preds, f"beam{beam} median {ms[len(ms) // 2]}ms p90 {ms[int(len(ms) * 0.9)]}ms (wall {dt:.1f}s)"


if __name__ == "__main__":
    which = sys.argv[1:] or ["mozc", *MODELS]
    for name in which:
        if name == "mozc":
            preds, timing = run_mozc()
        elif name.startswith("mozc+"):
            preds, timing = run_mozc([f"--zenz_model={MODELS[name[5:]][0]}"])
        else:
            preds, timing = run_zenz(*MODELS[name])
        print(score(name, preds))
        print(f"{'':18s} {timing}", flush=True)
