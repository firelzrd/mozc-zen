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

"""Confidence gating on short inputs: sweep theta.

Rule at Enter: if the top candidate is hiragana -> hiragana; else show it only
if its probability >= theta, otherwise hiragana.
Space once from hiragana -> the best candidate containing a kanji.
"""
import math
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import paths  # noqa: E402
BEAM = paths.BEAM
MODELS = paths.SHORT
DATA = sys.argv[1]
MODEL = sys.argv[2] if len(sys.argv) > 2 else "small"

items = []
section = ""
for line in open(DATA, encoding="utf-8"):
    line = line.rstrip("\n")
    if line.startswith("# ---"):
        section = line[6:7]
    if not line or line.startswith("#"):
        continue
    f = line.split("\t") + [""] * 4
    items.append({"ctx": f[0], "key": f[1], "label": f[2],
                  "forms": [x for x in f[3].split("|") if x], "sec": section})

inp = "".join(f"{it['ctx']}\t\t{it['key']}\n" for it in items)
p = subprocess.run([BEAM, MODELS[MODEL], "8", "8"], input=inp, capture_output=True,
                   text=True, errors="replace")
cands, cur = [], None
for line in p.stdout.splitlines():
    if line.startswith("== "):
        cur = []
        cands.append(cur)
    elif cur is not None and line.startswith("  "):
        parts = line.strip().split(" ", 2)
        if len(parts) == 3:
            cur.append((math.exp(float(parts[1])), parts[2]))
assert len(cands) == len(items), (len(cands), len(items))

is_kana = lambda s: all("ぁ" <= c <= "ゟ" or c == "ー" for c in s)
has_kanji = lambda s: any("一" <= c <= "鿿" or c in "々〆" for c in s)


PUNCT = "。、！？!?.,"


def clean(it, cs):
    # Drop punctuation the model appended that is not in the input; merge dups.
    out = {}
    for pr, t in cs:
        if not any(c in it["key"] for c in PUNCT):
            t = t.rstrip(PUNCT)
        if t:
            out[t] = out.get(t, 0) + pr
    return sorted(((pr, t) for t, pr in out.items()), reverse=True)


MODE = os.environ.get("MODE", "top1")


def decide(it, cs, theta):
    if not cs:
        return it["key"]
    if MODE == "mass":
        # Convert unless the hiragana candidates together are likely enough.
        p_kana = sum(pr for pr, t in cs if is_kana(t))
        p_conv = sum(pr for pr, t in cs if not is_kana(t))
        best = next(t for pr, t in cs if not is_kana(t)) if p_conv > 0 else it["key"]
        return best if p_conv / max(p_kana + p_conv, 1e-9) >= theta else it["key"]
    if is_kana(cs[0][1]):
        return it["key"]
    return cs[0][1] if cs[0][0] >= theta else it["key"]


def enter_ok(it, out):
    if it["label"] == "kana":
        return is_kana(out)
    if it["label"] == "kanji":
        return out in it["forms"]
    return is_kana(out) or out in it["forms"]


def space_ok(it, cs):
    first = next((t for _, t in cs if has_kanji(t)), None)
    return first in it["forms"]


if os.environ.get("CLEAN", "1") == "1":
    cands = [clean(it, cs) for it, cs in zip(items, cands)]

print(f"model={MODEL} n={len(items)}")
print("theta  " + "  ".join(f"{s}:enter" for s in "ABCD") + "   all   | space-once reach (B,C,D kanji/either)")
for theta in [0.0, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9]:
    by = {}
    for it, cs in zip(items, cands):
        a = by.setdefault(it["sec"], [0, 0])
        a[0] += enter_ok(it, decide(it, cs, theta)); a[1] += 1
    tot = sum(a[0] for a in by.values()) / sum(a[1] for a in by.values())
    sp = [space_ok(it, cs) for it, cs in zip(items, cands) if it["label"] in ("kanji", "either")]
    print(f"{theta:4.1f}   " + "  ".join(f"{by[s][0]:3d}/{by[s][1]:<3d}" for s in "ABCD")
          + f"   {tot:5.1%}  | {sum(sp)}/{len(sp)}")

theta = float(os.environ.get("THETA", "0.6"))
print(f"\nmisses at theta={theta}:")
for it, cs in zip(items, cands):
    out = decide(it, cs, theta)
    if not enter_ok(it, out) or (it["label"] in ("kanji", "either") and not space_ok(it, cs)):
        top = ", ".join(f"{t}({100 * pr:.0f}%)" for pr, t in cs[:4])
        print(f"  [{it['sec']}] {it['ctx']}|{it['key']} label={it['label']} enter={out} "
              f"{'' if enter_ok(it, out) else 'ENTER-NG '}{'' if it['label'] == 'kana' or space_ok(it, cs) else 'SPACE-NG'}  :: {top}")
