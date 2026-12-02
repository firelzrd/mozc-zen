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
#     * Neither the name of the copyright holder nor the names of its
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
"""User dictionary words as learned bias entries (zenz_learning.md §3, §7:
kName / kDictionary, no original, not triggered, no context): what they win
and what they break. The words are dict_words.tsv's (synthetic), each
alone (the entries of a case are its word's):

  b   the word's own sentence: a win where zenz's output has the surface;
  s   a sentence of AJIMEE or Mozc's regression test (triggereval.py's)
      whose reading has the word's reading and whose references do not
      have its surface: harm where the output without the bias is a
      reference and the one with it is not;
  w   the Mozc dictionary's words (data/dictionary_oss) whose reading has
      the word's reading, other than the word (one surface per reading, the
      lowest cost; the 20 cheapest readings per word), converted alone:
      harm where zenz writes the word without the bias and not with it;
      "same" where the reading is the word's (a homophone of the registered
      word), "inside" where the word's reading is inside a longer reading.

dicteval.py make   -> d/dict_in.tsv, d/dict_entries.tsv,
                      d/dict_entries_swapped.tsv (kName <-> kDictionary),
                      d/dict_entries_high.tsv (all of high priority,
                      forced: zenz_learning.md §7.5)
dicteval.py score NONE ON [SWAPPED]
"""
import os
import sys
from collections import defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
S = os.environ.get("LB_WORK", "/tmp/lb") + "/"
D = S + "d/"
DICT = os.path.join(HERE, "../../../../data/dictionary_oss")
WORDS_PER_ENTRY = 20

sys.path.insert(0, HERE)
import ctxeval  # noqa: E402
import triggereval  # noqa: E402


def read_words():
    words = []
    for line in open(os.path.join(HERE, "dict_words.tsv")):
        if line.startswith("#") or not line.strip():
            continue
        p = line.rstrip("\n").split("\t")
        words.append(dict(id=p[0], kind=p[1], reading=p[2], surface=p[3],
                          category=p[4], left=p[5], sentence=p[6]))
    return words


def dictionary_words(words):
    """Per word id: [(cost, reading, surface)] of other words."""
    best = {}  # (word id, reading) -> (cost, surface)
    for n in range(10):
        for line in open(os.path.join(DICT, f"dictionary0{n}.txt")):
            p = line.rstrip("\n").split("\t")
            if len(p) < 5:
                continue
            r, cost, w = p[0], int(p[3]), p[4]
            for e in words:
                if e["reading"] not in r or e["surface"] in w:
                    continue
                k = (e["id"], r)
                if k not in best or cost < best[k][0]:
                    best[k] = (cost, w)
    out = defaultdict(list)
    for (wid, r), (cost, w) in best.items():
        out[wid].append((cost, r, w))
    return {wid: sorted(v)[:WORDS_PER_ENTRY] for wid, v in out.items()}


def cases():
    """(case id, word, kind of case, left, reading, refs)."""
    words = read_words()
    out = []
    for e in words:
        out.append((f"{e['id']}@b", e, "b", e["left"], e["sentence"],
                    ["*" + e["surface"]]))
    for e in words:
        for sid, left, reading, refs in triggereval.sentences():
            if e["reading"] in reading and not any(e["surface"] in r
                                                   for r in refs):
                out.append((f"{e['id']}@{sid}", e, "s", left, reading, refs))
    dw = dictionary_words(words)
    for e in words:
        for i, (cost, r, w) in enumerate(dw.get(e["id"], [])):
            kind = "w_same" if r == e["reading"] else "w_inside"
            out.append((f"{e['id']}@dw{i:02d}", e, kind, "", r, ["*" + w]))
    return out


def make():
    C = cases()
    os.makedirs(D, exist_ok=True)
    with open(D + "dict_in.tsv", "w") as f:
        for cid, e, kind, left, reading, refs in C:
            f.write(f"{cid}\t{left}\t{reading}\n")
    swap = {"name": "dict", "dict": "name"}
    for name, k, extra in (("dict_entries", lambda k: k, ""),
                           ("dict_entries_swapped", lambda k: swap[k], ""),
                           ("dict_entries_high", lambda k: k, "\tforced")):
        with open(D + name + ".tsv", "w") as f:
            for cid, e, *_ in C:
                f.write(f"{cid}\t{e['reading']}\t\t{e['surface']}\t"
                        f"{k(e['kind'])}\t0{extra}\n")
    print(len(C), "cases of", len(read_words()), "words", file=sys.stderr)


def length_bucket(reading):
    n = len(reading)
    return "2" if n <= 2 else "3" if n == 3 else ">=4"


def score(none_path, on_path, swapped_path=None):
    base, on = (ctxeval.load(p) for p in (none_path, on_path))
    swapped = ctxeval.load(swapped_path) if swapped_path else None
    C = cases()
    right = triggereval.right
    # (case kind, group) -> [cases, right without, right with, changed, harm]
    tab = defaultdict(lambda: [0, 0, 0, 0, 0])
    harms = defaultdict(list)
    wins = []
    differ = 0
    for cid, e, kind, left, reading, refs in C:
        b, o = base.get(cid), on.get(cid)
        if b is None or o is None:
            continue
        differ += swapped is not None and swapped.get(cid) != o
        for group in ("all", "len " + length_bucket(e["reading"]),
                      "kind " + e["kind"], "cat " + e["category"]):
            t = tab[(kind, group)]
            t[0] += 1
            t[1] += right(b, refs)
            t[2] += right(o, refs)
            t[3] += o != b
            if kind != "b" and right(b, refs) and not right(o, refs):
                t[4] += 1
        if kind == "b":
            wins.append((cid, e["reading"], e["surface"], b, o,
                         right(b, refs), right(o, refs)))
        elif right(b, refs) and not right(o, refs):
            harms[kind].append((cid, e["reading"], e["surface"], reading,
                                refs[0], b, o))
    if swapped is None:
        print(f"{len(C)} cases")
    else:
        print(f"{len(C)} cases; kind swapped (kName <-> kDictionary): "
              f"{differ} outputs differ")
    for kind, title in (("b", "b: the word's own sentence (right: has it)"),
                        ("s", "s: corpus sentences with the reading"),
                        ("w_same", "w same: a homophone written otherwise"),
                        ("w_inside", "w inside: the reading inside a word")):
        print(f"\n## {title}")
        print(f"{'group':14s} {'n':>5s} {'right-':>7s} {'right+':>7s} "
              f"{'changed':>8s} {'harm':>5s}")
        for (k, group), t in sorted(tab.items()):
            if k == kind:
                print(f"{group:14s} {t[0]:5d} {t[1]:7d} {t[2]:7d} {t[3]:8d} "
                      f"{t[4]:5d}")
    print("\n## b: each word (without -> with)")
    for cid, r, w, b, o, rb, ro in wins:
        mark = "win" if ro and not rb else "kept" if ro else (
            "LOST" if rb else "miss")
        print(f"  {cid:8s} {r}->{w}: {mark}: {b} -> {o}")
    for kind in ("s", "w_same", "w_inside"):
        print(f"\n## harm, {kind}")
        for cid, r, w, reading, ref, b, o in harms[kind]:
            print(f"  {cid:12s} {r}->{w} | {reading} | {b} -> {o}")


if __name__ == "__main__":
    if sys.argv[1] == "make":
        make()
    elif sys.argv[1] == "score":
        score(*sys.argv[2:5])
