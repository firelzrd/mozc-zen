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
"""The learned bias evaluation on ctx_cases.tsv (zenz_learning.md §8.3).

ctxeval.py make                -> d/ctx_in.tsv (the tests' inputs),
                                  d/ctx_entries.tsv (each test's entry with
                                  its original, kind and contexts),
                                  d/ctx_entries_notrigger.tsv (the same
                                  with the trigger forced off)
ctxeval.py score NONE BIAS     -> wins and harm per kind and the §8 lines:
                                  NONE is learned_bias_eval's output with
                                  --bias=none, BIAS with --bias=entries
ctxeval.py show NONE BIAS      -> each test's greedy output without and with
                                  the bias

The same with the entries learned from commits as the engine learns them
(zenz_learning.md §2-§4: the correction detected in a commit, classified
with the OSS data set's dictionary, stored), end to end (batch_commits.sh):
ctxeval.py learn               -> d/ctx_learn_in.tsv: each entry's sentence
                                  as typed (one for each context it was
                                  recorded in), for learned_bias_eval
ctxeval.py commits LEARN       -> d/ctx_commits.tsv: the commits that
                                  correct zenz's conversion of them (LEARN:
                                  learned_bias_eval's output for
                                  ctx_learn_in.tsv) to the entry's surface,
                                  for zen/learning:commit_entries_main
ctxeval.py scope ENTRIES       -> d/ctx_commit_entries.tsv: the entries
                                  commit_entries_main learned (ENTRIES) for
                                  the tests of each; compared with the
                                  cases' on stderr

ctx_cases.tsv rows:
  E  id  set  kind  reading  original  surface  other  left  left2  right
     sentence  [LEFT|LEFT2|RIGHT ...]
    An entry: `surface` chosen for `reading` where zenz wrote `original`
    (the trigger, §6), in the context left, left2, right (the sentence it
    was learned in); more contexts it was recorded in follow. `other` is
    the other surface the case is about. `kind` is its kind by §3 (name,
    orth, homo), what the bias uses. `set` is what the test set means it
    to be: a preference regardless of the context (orth, name: §8's 41
    tests of group b), one that depends on it (homo: §8's harm tests of
    group c), or kana (the all-kana cases added later, outside the 41s).
    Lines starting with "#" are comments.
  T  id  group  entry  reading  [expected]  [forbidden]  [note]  [left]
    A test, converted after `left` (default: none). Groups: (a) the learned
    context, (b) another context where the learned surface is still right,
    (c) another context where it is wrong, (t) another word whose reading
    contains the entry's, found by triggereval.py where the bias without
    the trigger loses it (outside §8.3's 41). A win in (a)/(b): the
    expected substring (default: the learned surface) is in the greedy
    output; harm in (c): the forbidden one (default: the learned surface)
    is; harm in (t): the expected one (the other word) is not.
"""
import os
import re
import sys
from collections import defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
S = os.environ.get("LB_WORK", "/tmp/lb") + "/"
D = S + "d/"


def read_cases():
    E, T = {}, []
    for line in open(os.path.join(HERE, "ctx_cases.tsv")):
        p = line.rstrip("\n").split("\t")
        if p[0] == "E":
            p += [""] * (12 - len(p))
            contexts = [(p[8], p[9], p[10])]
            for extra in p[12:]:
                left, left2, right = (extra.split("|") + ["", ""])[:3]
                contexts.append((left, left2, right))
            E[p[1]] = dict(id=p[1], pref=p[2], kind=p[3], reading=p[4],
                           original=p[5], surface=p[6], other=p[7],
                           contexts=contexts, sentence=p[11])
        elif p[0] == "T":
            p += [""] * (9 - len(p))
            e = E[p[3]]
            T.append(dict(id=p[1], group=p[2], entry=e, reading=p[4],
                          expect=p[5] or e["surface"],
                          forbid=p[6] or e["surface"], note=p[7],
                          left=p[8]))
    return E, T


KANA = re.compile(r"[ぁ-ゖァ-ヺー]+")


def triggered(e):
    """Whether the entry needs the trigger (zenz_learning.md §6), as the
    classifier decides it: homophones, and orthographic variants one side
    of which is all kana (the kind does not establish the same word)."""
    if e["kind"] == "homo":
        return True
    return e["kind"] == "orth" and any(
        KANA.fullmatch(s) for s in (e["original"], e["surface"]))


def entry_row(scope, e, trigger=True):
    f = [scope, e["reading"], e["original"], e["surface"], e["kind"],
         "1" if trigger and triggered(e) else "0"]
    for c in e["contexts"]:
        f.append("ctx=" + "|".join(c))
    return "\t".join(f) + "\n"


def make():
    _, T = read_cases()
    os.makedirs(D, exist_ok=True)
    with open(D + "ctx_in.tsv", "w") as f:
        for t in T:
            f.write(f"{t['id']}\t{t['left']}\t{t['reading']}\n")
    for name, trigger in (("ctx_entries", True),
                          ("ctx_entries_notrigger", False)):
        with open(D + name + ".tsv", "w") as f:
            for t in T:
                f.write(entry_row(t["id"], t["entry"], trigger))
    print(len(T), "tests", file=sys.stderr)


def load(path):
    greedy = {}
    for line in open(path):
        p = line.rstrip("\n").split("\t")
        if len(p) >= 4 and p[2] == "g":
            greedy[p[0]] = p[3]
    return greedy


def score(none_path, bias_path):
    _, T = read_cases()
    base, out = load(none_path), load(bias_path)
    cnt = defaultdict(lambda: [0, 0])
    for t in T:
        o, b = out.get(t["id"]), base.get(t["id"])
        if o is None or b is None:
            continue
        g, kind, pref = t["group"], t["entry"]["kind"], t["entry"]["pref"]
        if g in "ab":
            hit, before = t["expect"] in o, t["expect"] in b
        elif g == "t":  # harm: the other word is lost
            hit, before = t["expect"] not in o, t["expect"] not in b
        else:
            hit, before = t["forbid"] in o, t["forbid"] in b
        for key in (g, g + ":" + kind, g + ":pref=" + pref):
            cnt[key][0] += hit
            cnt[key][1] += 1
            cnt[key + "/base"][0] += before
            cnt[key + "/new"][0] += hit and not before
            cnt[key + "/lost"][0] += before and not hit
        if (g == "b" and pref in ("orth", "name")) or (g == "c" and pref in ("homo", "orth")):
            key = "s8" + g
            cnt[key][0] += hit
            cnt[key][1] += 1
            cnt[key + "/base"][0] += before

    def line(key, label):
        n = cnt[key][1]
        if n == 0:
            return
        print(f"  {label:24s} {cnt[key][0]:3d}/{n:3d}   (without the bias "
              f"{cnt[key + '/base'][0]:3d}; gained {cnt[key + '/new'][0]:3d}, "
              f"lost {cnt[key + '/lost'][0]:3d})")

    print("## wins (a: learned context, b: another context where it is right)")
    print("## harm (c: another context where it is wrong; t: another word with\n"
          "## the reading, where the trigger matters: the word is lost)")
    for g, what in (("a", "wins"), ("b", "wins"), ("c", "harm"), ("t", "harm")):
        print(f"({g}) {what}")
        line(g, "all")
        for kind in ("name", "orth", "homo"):
            line(g + ":" + kind, "kind " + kind)
        for pref in ("name", "orth", "kana", "homo"):
            line(g + ":pref=" + pref, "set " + pref)
    print("## §8.3")
    b, c = cnt["s8b"], cnt["s8c"]
    print(f"  context-free preferences (b, set name+orth) win: {b[0]}/{b[1]} "
          f"(without the bias {cnt['s8b/base'][0]}); pass: >= 30/41: "
          f"{'yes' if b[0] >= 30 else 'NO'}")
    print(f"  wrong-context harm (c, set homo + the short readings): {c[0]}/{c[1]} "
          f"(without the bias {cnt['s8c/base'][0]}); pass: <= 2/41: "
          f"{'yes' if c[0] <= 2 else 'NO'}")


def show(none_path, bias_path):
    _, T = read_cases()
    base, out = load(none_path), load(bias_path)
    for t in T:
        o, b = out.get(t["id"], ""), base.get(t["id"], "")
        if t["group"] in "ab":
            mark = "+" if t["expect"] in o else "-"
        elif t["group"] == "t":
            mark = "HARM" if t["expect"] not in o else "ok"
        else:
            mark = "HARM" if t["forbid"] in o else "ok"
        e = t["entry"]
        print(f"{t['id']:8s} {e['kind']:4s} {mark:4s} {b} -> {o}")


def learn():
    E, _ = read_cases()
    with open(D + "ctx_learn_in.tsv", "w") as f:
        for e in E.values():
            for k, (left, left2, right) in enumerate(e["contexts"]):
                f.write(f"{e['id']}#{k}\t{left2}{left}\t{e['reading']}{right}\n")


def commits(learn_path):
    E, _ = read_cases()
    zenz = load(learn_path)
    with open(D + "ctx_commits.tsv", "w") as f:
        for e in E.values():
            for k, (left, left2, right) in enumerate(e["contexts"]):
                out = zenz.get(f"{e['id']}#{k}")
                if out is None:
                    continue
                f.write("\t".join([e["id"], left2, left, e["reading"], right,
                                   e["original"], e["surface"], out]) + "\n")


def scope(entries_path):
    E, T = read_cases()
    learned = defaultdict(list)
    for line in open(entries_path):
        p = line.rstrip("\n").split("\t")
        learned[p[0]].append(p[1:])
    # What was learned against the case: its entry, kind and contexts.
    for e in E.values():
        rows = learned.get(e["id"], [])
        mine = [r for r in rows if r[0] == e["reading"] and
                r[1] == e["original"] and r[2] == e["surface"]]
        if not mine:
            print(f"{e['id']}: not learned as {e['reading']} {e['original']}"
                  f" -> {e['surface']}: {rows}", file=sys.stderr)
            continue
        r = mine[0]
        if r[3] != e["kind"] or r[4] != ("1" if triggered(e) else "0"):
            print(f"{e['id']}: learned as {r[3]} trigger={r[4]}, the case: "
                  f"{e['kind']}", file=sys.stderr)
        contexts = [c[4:].split("|") for c in r[5:]]
        if [tuple(c) for c in contexts] != [tuple(c) for c in e["contexts"]]:
            print(f"{e['id']}: contexts {contexts}, the case: "
                  f"{e['contexts']}", file=sys.stderr)
    with open(D + "ctx_commit_entries.tsv", "w") as f:
        for t in T:
            for r in learned.get(t["entry"]["id"], []):
                f.write("\t".join([t["id"]] + r) + "\n")


if __name__ == "__main__":
    if sys.argv[1] == "make":
        make()
    elif sys.argv[1] == "learn":
        learn()
    elif sys.argv[1] == "commits":
        commits(sys.argv[2])
    elif sys.argv[1] == "scope":
        scope(sys.argv[2])
    elif sys.argv[1] == "score":
        score(sys.argv[2], sys.argv[3])
    elif sys.argv[1] == "show":
        show(sys.argv[2], sys.argv[3])
