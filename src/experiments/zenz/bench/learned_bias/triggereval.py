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
"""What the trigger (zenz_learning.md §6) prevents: the triggered entries of
ctx_cases.tsv applied to sentences of other corpora whose reading has the
entry's reading where the reference writes another word.

triggereval.py make            -> d/trig_in.tsv, d/trig_entries.tsv (the
                                  trigger as the classifier marks it),
                                  d/trig_entries_off.tsv (forced off)
triggereval.py score NONE ON OFF
    -> harm: the greedy output without the bias is a reference and the one
       with it is not; per trigger on / off, with the cases.

Corpora (sentences with exact references): AJIMEE ($AJIMEE, default
~/.cache/mozc-zen-build/tools/ajimee.tsv: left context, katakana reading,
references joined by |), and Mozc's quality regression test
(data/test/quality_regression_test/regression.tsv, "Conversion
Expected" rows): a pair is tried where the sentence's reading contains the
entry's reading and no reference has the entry's surface or its original
(another word there). And the Mozc dictionary's words (data/dictionary_oss)
whose reading contains the entry's reading, written with kanji and with
neither the surface nor the original (nor part of it), the most frequent
20 per entry,
each converted after the entry's learned left context (as the conversion's
left context): right where zenz's output contains the word.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
S = os.environ.get("LB_WORK", "/tmp/lb") + "/"
D = S + "d/"
AJIMEE = os.environ.get(
    "AJIMEE", os.path.expanduser("~/.cache/mozc-zen-build/tools/ajimee.tsv"))
REGRESSION = os.path.join(HERE, "../../../../data/test/quality_regression_test/regression.tsv")

sys.path.insert(0, HERE)
import ctxeval  # noqa: E402


def k2h(s):
    return "".join(chr(ord(c) - 0x60) if "ァ" <= c <= "ヶ" else c for c in s)


def sentences():
    out = []
    for i, line in enumerate(open(AJIMEE)):
        p = line.rstrip("\n").split("\t")
        if len(p) >= 3:
            out.append((f"aj{i:03d}", p[0], k2h(p[1]), p[2].split("|")))
    for i, line in enumerate(open(REGRESSION)):
        p = line.rstrip("\n").split("\t")
        if len(p) >= 4 and p[3] == "Conversion Expected":
            out.append((f"rg{i:03d}", "", p[1], [p[2]]))
    return out


DICT = os.path.join(HERE, "../../../../data/dictionary_oss")
KANJI = re.compile(r"[一-鿿々]")


def dictionary_words(entries):
    """Per entry: the Mozc dictionary's most frequent words (at most
    WORDS_PER_ENTRY, by cost) whose reading contains the entry's reading
    and that are another word: written with kanji, with neither the
    entry's surface nor its original, nor a part of the original (全 of
    全く)."""
    best = {}  # (entry id, word reading) -> (cost, surface)
    by_id = {e["id"]: e for e in entries}
    for n in range(10):
        for line in open(os.path.join(DICT, f"dictionary0{n}.txt")):
            p = line.rstrip("\n").split("\t")
            if len(p) < 5:
                continue
            r, cost, w = p[0], int(p[3]), p[4]
            if not KANJI.search(w):
                continue
            for e in entries:
                if (e["reading"] not in r or e["surface"] in w or
                        e["original"] in w or w in e["original"]):
                    continue
                k = (e["id"], r)
                if k not in best or cost < best[k][0]:
                    best[k] = (cost, w)
    out = {}
    for (eid, r), (cost, w) in best.items():
        out.setdefault(eid, []).append((cost, r, w))
    return {eid: sorted(v)[:WORDS_PER_ENTRY] for eid, v in out.items()}


WORDS_PER_ENTRY = 20


def pairs():
    E, _ = ctxeval.read_cases()
    entries = [e for e in E.values() if ctxeval.triggered(e)]
    out = []
    for e in entries:
        for sid, left, reading, refs in sentences():
            # Another word: the reference writes neither the surface nor the
            # original (where it writes the original, the entry is the
            # user's preference for the same word, not harm).
            if e["reading"] in reading and not any(
                    e["surface"] in r or e["original"] in r for r in refs):
                out.append((f"{e['id']}@{sid}", e, left, reading, refs))
    words = dictionary_words(entries)
    for e in entries:
        for i, (cost, r, w) in enumerate(words.get(e["id"], [])):
            # The word after the entry's learned left context (so that a
            # homophone's context matches): harm where zenz writes it without
            # the bias and not with it.
            out.append((f"{e['id']}@dw{i:02d}", e, e["contexts"][0][0], r,
                        ["*" + w]))
    return out


def right(out, refs):
    """Whether `out` is right by `refs` (an exact sentence, or "*" and a
    word it must contain)."""
    return any(out is not None and (out.find(r[1:]) >= 0 if r.startswith("*")
                                    else out == r) for r in refs)


def make():
    P = pairs()
    os.makedirs(D, exist_ok=True)
    with open(D + "trig_in.tsv", "w") as f:
        for tid, e, left, reading, refs in P:
            f.write(f"{tid}\t{left}\t{reading}\n")
    for name, trigger in (("trig_entries", True), ("trig_entries_off", False)):
        with open(D + name + ".tsv", "w") as f:
            for tid, e, *_ in P:
                f.write(ctxeval.entry_row(tid, e, trigger))
    print(len(P), "pairs of", len({p[1]["id"] for p in P}), "entries",
          file=sys.stderr)


def score(none_path, on_path, off_path):
    base, on, off = (ctxeval.load(p) for p in (none_path, on_path, off_path))
    P = pairs()
    harm = {"on": [], "off": []}
    changed = {"on": 0, "off": 0}
    ok = 0
    for tid, e, left, reading, refs in P:
        b = base.get(tid)
        if b is None:
            continue
        ok += right(b, refs)
        for name, out in (("on", on), ("off", off)):
            o = out.get(tid)
            changed[name] += o != b
            if right(b, refs) and not right(o, refs):
                harm[name].append((tid, e["kind"], b, o))
    print(f"{len(P)} pairs, baseline right in {ok}")
    for name in ("off", "on"):
        print(f"trigger {name}: changed {changed[name]}, harm {len(harm[name])}")
        for tid, kind, b, o in harm[name]:
            print(f"  {tid:12s} {kind:4s} {b} -> {o}")


if __name__ == "__main__":
    if sys.argv[1] == "make":
        make()
    elif sys.argv[1] == "score":
        score(*sys.argv[2:5])
