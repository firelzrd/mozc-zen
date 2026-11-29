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

"""Per-span confidence gating prototype.

For each input: zenz beam candidates (with probabilities) + Mozc bunsetsu
spans over the reading. Each candidate is aligned to the reading (kana in the
output must match the reading; other chars consume 1..6 reading chars). The
confidence of a span is the probability mass of candidates whose text for that
span equals the top candidate's. Spans below theta are shown as kana.

usage: span_gate.py demo            # a few hand examples
       span_gate.py ajimee [model]  # AJIMEE-Bench sweep (whole vs span gating)
"""
import functools
import json
import math
import os
import subprocess
import time
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import paths  # noqa: E402
BEAM = paths.BEAM
SEG = paths.LIVE_EXP
MODELS = paths.SHORT
PUNCT = "。、！？!?.,"


def kata2hira(s):
    return "".join(chr(ord(c) - 0x60) if "ァ" <= c <= "ヶ" else c for c in s)


def is_kana(c):
    return "ぁ" <= c <= "ゟ" or "ァ" <= c <= "ヺ" or c == "ー"


def all_hira(s):
    return all("ぁ" <= c <= "ゟ" or c == "ー" for c in s)


def align(reading, text):
    """Return b: list of len(reading)+1, b[i] = text index at reading pos i or None."""
    R, T = len(reading), len(text)

    @functools.lru_cache(maxsize=None)
    def go(i, j):
        if i == R and j == T:
            return ()
        if i > R or j >= T:
            return None
        c = text[j]
        if is_kana(c) or c in PUNCT or c in "「」『』（）()・":
            if i < R and kata2hira(c) == reading[i]:
                rest = go(i + 1, j + 1)
                if rest is not None:
                    return ((i, j),) + rest
            # a kana char that does not match: allow only as a 1:1 substitution
            # for katakana words with irregular spelling (e.g. ヴ)
            return None
        for k in range(1, 7):
            rest = go(i + k, j + 1)
            if rest is not None:
                return ((i, j),) + rest
        return None

    path = go(0, 0)
    if path is None:
        return None
    b = [None] * (R + 1)
    for i, j in path:
        b[i] = j
    b[R] = T
    return b


def span_texts(reading, text, spans):
    b = align(reading, text)
    if b is None:
        return None
    out, pos = [], 0
    for sp in spans:
        a, e = pos, pos + len(sp)
        pos = e
        out.append(text[b[a]:b[e]] if b[a] is not None and b[e] is not None else None)
    return out


def run_beam(model, items, beam=8):
    inp = "".join(f"{it['ctx']}\t\t{it['key']}\n" for it in items)
    p = subprocess.run([BEAM, MODELS[model], str(beam), "8"], input=inp, capture_output=True,
                       text=True, errors="replace")
    res, cur = [], None
    for line in p.stdout.splitlines():
        if line.startswith("== "):
            cur = []
            res.append(cur)
        elif cur is not None and line.startswith("  "):
            parts = line.strip().split(" ", 2)
            if len(parts) == 3:
                cur.append((math.exp(float(parts[1])), parts[2]))
    assert len(res) == len(items)
    cleaned = []
    for it, cs in zip(items, res):
        merged = {}
        for pr, t in cs:
            if not any(c in it["key"] for c in PUNCT):
                t = t.rstrip(PUNCT)
            if t:
                merged[t] = merged.get(t, 0) + pr
        cleaned.append(sorted(((pr, t) for t, pr in merged.items()), reverse=True))
    return cleaned


def run_seg(items):
    p = subprocess.run([SEG, "--mode=seg"], input="".join(it["key"] + "\n" for it in items),
                       capture_output=True, text=True)
    segs = [l.split("|") if l else [] for l in p.stdout.splitlines()]
    out = []
    for it, sg in zip(items, segs):
        out.append(sg if "".join(sg) == it["key"] else [it["key"]])
    return out


def gate_span(it, cands, spans, theta):
    """Return (display_parts, is_kana_flags)."""
    if not cands:
        return list(spans), [True] * len(spans), list(spans)
    top_p, top = cands[0]
    # Merge Mozc spans whose boundary falls inside a kanji run of the top text.
    b = align(it["key"], top)
    if b is not None:
        merged, cur, pos = [], "", 0
        for sp in spans:
            cur += sp
            pos += len(sp)
            if b[pos] is not None:
                merged.append(cur)
                cur = ""
        if cur:
            merged.append(cur)
        spans = merged
    top_sp = span_texts(it["key"], top, spans)
    if top_sp is None:  # cannot align top: fall back to whole gating
        ok = top_p >= theta and not all_hira(top)
        return ([top] if ok else [it["key"]]), [not ok], [it["key"]]
    mass = sum(p for p, _ in cands)
    agree = [0.0] * len(spans)
    for p, t in cands:
        st = span_texts(it["key"], t, spans)
        if st is None:
            continue
        for k in range(len(spans)):
            if st[k] == top_sp[k]:
                agree[k] += p
    parts, kana = [], []
    for k, sp in enumerate(spans):
        conf = agree[k] / mass
        if all_hira(top_sp[k]) or conf >= theta:
            parts.append(top_sp[k]); kana.append(all_hira(top_sp[k]))
        else:
            parts.append(sp); kana.append(True)
    return parts, kana, spans


def gate_whole(it, cands, theta):
    if not cands or all_hira(cands[0][1]) or cands[0][0] < theta:
        return it["key"]
    return cands[0][1]


def demo(model="small"):
    items = [{"ctx": c, "key": k} for c, k in [
        ("疲れた", "からだが、まだがんばれる"), ("疲れた", "からだがいたい"), ("", "つかれたからだがおもい"),
        ("私の", "からだ"), ("それは重要である", "からだ"), ("", "おちゃにいれたてがあつい"),
        ("", "きしゃのきしゃはきしゃできしゃしました"), ("", "あしたのかいぎのしりょうをおくります"),
        ("", "かい"), ("", "はし"), ("ご飯を食べるときは", "はし")]]
    cands = run_beam(model, items)
    spans = run_seg(items)
    for theta in (0.5,):
        print(f"theta={theta} model={model}")
        for it, cs, sp in zip(items, cands, spans):
            parts, _, _ = gate_span(it, cs, sp, theta)
            print(f"  [{it['ctx']}] {it['key']}\n     whole: {gate_whole(it, cs, theta)}\n     span : {'|'.join(parts)}"
                  f"\n     top  : {cs[0][1] if cs else ''} ({100 * cs[0][0]:.0f}%)")


def ajimee(model="small"):
    data = json.load(open(paths.AJIMEE))
    items = [{"ctx": d["context_text"], "key": kata2hira(d["input"]), "refs": d["expected_output"]} for d in data]
    cands = run_beam(model, items)
    spans = run_seg(items)
    print(f"model={model} n={len(items)}")
    print("theta | WHOLE: exact  harmful  all-kana | SPAN: exact  harmful  safe(kana-left)  spans: wrong-kanji / kana-needs-space / total")
    for theta in (0.0, 0.3, 0.5, 0.7, 0.9):
        w_exact = w_harm = w_kana = 0
        s_exact = s_harm = s_safe = 0
        sp_wrong = sp_kana = sp_tot = 0
        for it, cs, sp in zip(items, cands, spans):
            wd = gate_whole(it, cs, theta)
            if wd in it["refs"]:
                w_exact += 1
            elif wd == it["key"]:
                w_kana += 1
            else:
                w_harm += 1
            parts, kana, sp = gate_span(it, cs, sp, theta)
            disp = "".join(parts)
            if disp in it["refs"]:
                s_exact += 1
            # compare per span against the best-matching reference
            best = None
            for r in it["refs"]:
                rt = span_texts(it["key"], r, sp) if len(parts) == len(sp) else None
                if rt is None:
                    continue
                wrong = sum(1 for k in range(len(sp)) if not kana[k] and parts[k] != rt[k])
                needs = sum(1 for k in range(len(sp)) if kana[k] and parts[k] != rt[k])
                if best is None or (wrong, needs) < best:
                    best = (wrong, needs)
            if best is None:  # could not align references; judge whole string
                best = (0, 0) if disp in it["refs"] else (1, 0)
            sp_wrong += best[0]; sp_kana += best[1]; sp_tot += len(sp)
            if disp not in it["refs"]:
                if best[0] > 0:
                    s_harm += 1
                else:
                    s_safe += 1
        n = len(items)
        print(f"{theta:4.1f}  |        {w_exact / n:5.1%}  {w_harm / n:6.1%}  {w_kana / n:6.1%}  |"
              f"       {s_exact / n:5.1%}  {s_harm / n:6.1%}  {s_safe / n:6.1%}            "
              f"{sp_wrong} / {sp_kana} / {sp_tot}")


def run_greedy(model, items):
    """Greedy decode; returns [(text, [prob per character])] per item."""
    inp = "".join(f"{it['ctx']}\t\t{it['key']}\n" for it in items)
    exe = os.path.join(paths.WORK, "bin", "zenz_greedy")
    p = subprocess.run([exe, MODELS[model], "8"], input=inp.encode(), capture_output=True)
    res, cur = [], None
    pending, pending_p = b"", 1.0
    for raw in p.stdout.split(b"\n"):
        if raw.startswith(b"== "):
            cur = {"chars": [], "probs": []}
            res.append(cur)
            pending, pending_p = b"", 1.0
            continue
        if cur is None or b"\t" not in raw:
            continue
        piece, prob = raw.rsplit(b"\t", 1)
        if piece == b"</s>":
            continue
        pending += piece
        pending_p *= float(prob)
        try:
            text = pending.decode("utf-8")
        except UnicodeDecodeError:
            continue  # byte token in the middle of a character
        for k, ch in enumerate(text):
            cur["chars"].append(ch)
            cur["probs"].append(pending_p if k == 0 else 1.0)
        pending, pending_p = b"", 1.0
    assert len(res) == len(items), (len(res), len(items))
    out = []
    for it, r in zip(items, res):
        text = "".join(r["chars"])
        probs = r["probs"]
        if not any(c in it["key"] for c in PUNCT):
            while text and text[-1] in PUNCT:
                text, probs = text[:-1], probs[:-1]
        out.append((text, probs))
    return out


def gate_token(it, text, probs, spans, theta):
    """Per-span gating from token probabilities: a span is kept if the
    product of its characters' probabilities is >= theta."""
    b = align(it["key"], text)
    if b is None:
        return [it["key"]], [True], [it["key"]]
    merged, cur, pos = [], "", 0
    for sp in spans:
        cur += sp
        pos += len(sp)
        if b[pos] is not None:
            merged.append(cur)
            cur = ""
    if cur:
        merged.append(cur)
    parts, kana, pos = [], [], 0
    for sp in merged:
        a, e = pos, pos + len(sp)
        pos = e
        va, ve = b[a], b[e]
        seg = text[va:ve]
        conf = 1.0
        for q in probs[va:ve]:
            conf *= q
        if all_hira(seg) or conf >= theta:
            parts.append(seg); kana.append(all_hira(seg))
        else:
            parts.append(sp); kana.append(True)
    return parts, kana, merged


def ajimee_compare(model="small"):
    data = json.load(open(paths.AJIMEE))
    items = [{"ctx": d["context_text"], "key": kata2hira(d["input"]), "refs": d["expected_output"]} for d in data]
    t = time.time(); cands = run_beam(model, items, beam=4); tb = time.time() - t
    t = time.time(); greedy = run_greedy(model, items); tg = time.time() - t
    spans = run_seg(items)
    print(f"model={model} n={len(items)}  wall: beam4 {tb:.1f}s  greedy {tg:.1f}s")
    print("theta | method | exact  harmful-sentences  wrong-kanji-spans  kana-left-spans")

    def score(parts, kana, sp, it):
        disp = "".join(parts)
        best = None
        for r in it["refs"]:
            rt = span_texts(it["key"], r, sp) if len(parts) == len(sp) else None
            if rt is None:
                continue
            wrong = sum(1 for k in range(len(sp)) if not kana[k] and parts[k] != rt[k])
            needs = sum(1 for k in range(len(sp)) if kana[k] and parts[k] != rt[k])
            if best is None or (wrong, needs) < best:
                best = (wrong, needs)
        if best is None:
            best = (0, 0) if disp in it["refs"] else (1, 0)
        return disp in it["refs"], best

    for theta in (0.0, 0.3, 0.5, 0.7):
        for name in ("beam", "token"):
            ex = harm = w = k = 0
            for it, cs, g, sp in zip(items, cands, greedy, spans):
                if name == "beam":
                    parts, kana, used = gate_span(it, cs, sp, theta)
                else:
                    parts, kana, used = gate_token(it, g[0], g[1], sp, theta)
                e, (wr, nd) = score(parts, kana, used, it)
                ex += e; w += wr; k += nd
                harm += (not e) and wr > 0
            n = len(items)
            print(f"{theta:4.1f}  | {name:5s}  | {ex / n:5.1%}  {harm / n:6.1%}  {w:4d}  {k:4d}")


if __name__ == "__main__":
    mode = sys.argv[1] if len(sys.argv) > 1 else "demo"
    model = sys.argv[2] if len(sys.argv) > 2 else "small"
    {"demo": demo, "ajimee": ajimee, "compare": ajimee_compare}[mode](model)
