#!/usr/bin/env python3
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

"""Measures what zenz's learning does with a sequence of corrections, with
the real engine and a real model (docs/design_doc/zenz_learning.md; the
sequences users reported):

  measure_learning.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]

For each model it makes the corrections of each scenario one after the
other in a profile (zen_learning.db, no Mozc history), prints what was shown
before each, the entries the store holds after it (kind, reading, original,
surface, contexts, count, loss, gap) and what each probe reading shows
after the sequence. A correction is made by the list of the whole sentence
(Space) when the corrected text is in it, else by the block's candidates
after a cut. Prints only; the checks are in the tests.
MOZC_ZEN_DATA_DIR is /usr/share/mozc-zen if not set.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SETTLE = ["{W}"] * 12

# (name, [(typed, corrected, cut)], probes)
# cut: None = the list of the whole sentence; (n, block) = cut n characters
# before the end (Shift+Left n times) and choose `block` among the first
# block's candidates.
SCENARIOS = [
    ("azunyan: azu->アズ, then the whole to あずにゃん",
     [("azunyanperopero", "アズにゃんぺろぺろ", (7, "アズ")),
      ("azunyanperopero", "あずにゃんぺろぺろ", (4, "あずにゃん"))],
     ["azunyanperopero", "azunyanha", "azunyankara", "azunyanto",
      "azunyan", "azu"]),
    ("honkon: 香港はいい街, then ホンコンはいい芸人",
     [("honkonhaiimachi", "香港はいい街", None),
      ("honkonhaiigeininn", "ホンコンはいい芸人", None)],
     ["honkonhaiimachi", "honkonhaiigeininn", "honkonhaii", "honkonha"]),
    ("honkon: ホンコンはいい芸人, then 香港はいい街",
     [("honkonhaiigeininn", "ホンコンはいい芸人", None),
      ("honkonhaiimachi", "香港はいい街", None)],
     ["honkonhaiimachi", "honkonhaiigeininn", "honkonhaii", "honkonha"]),
    ("ima: 今何時 (the whole), then what follows いま",
     [("imananji", "今何時", None)],
     ["imananji", "imayattemasu", "imakara", "ima", "imananjidesuka"]),
    ("ima: いまなんじ (the whole), then 今何時 and what follows いま",
     [("imananji", "いまなんじ", None), ("imananji", "今何時", None)],
     ["imananji", "imayattemasu", "imakara", "ima"]),
]


def run(client, model, profile, keys):
    env = dict(os.environ)
    env["MOZC_ZENZ_MODEL"] = model
    env.setdefault("MOZC_ZEN_DATA_DIR", "/usr/share/mozc-zen")
    out = subprocess.run(
        [client, "--profile=" + profile, "--key_interval_ms=300"] + keys,
        env=env, capture_output=True, text=True, timeout=900)
    return out.stdout + out.stderr


def last_preedit(output, key="W"):
    shown = re.findall(r"key '%s' [^\n]*?preedit=\[(.*?)\]" % key, output)
    return shown[-1] if shown else None


def entries(profile):
    db = os.path.join(profile, "zen_learning.db")
    if not os.path.exists(db):
        return ["(no zen_learning.db)"]
    dump = os.path.join(HERE, "dump_learned_db.py")
    out = subprocess.run([sys.executable, dump, db], capture_output=True,
                         text=True)
    return (out.stdout + out.stderr).splitlines()


def correct(client, model, profile, typed, corrected, cut):
    """Makes one correction in `profile`; returns what was shown before."""
    scratch = tempfile.mkdtemp()
    try:
        for f in os.listdir(profile):
            if f.endswith(".db"):
                shutil.copy(os.path.join(profile, f), scratch)
        if cut is None:
            listing = run(client, model, scratch,
                          [typed, "{W}", "{W}", "{SP}", "{ESC}"])
            before = last_preedit(listing)
            names = []
            for c in re.findall(r"candidates=PREDICTION\(\d+\) \[(.*)\]",
                                listing)[-1:]:
                names = [x.lstrip("*") for x in c.split(" ")]
            if corrected == before:
                return before, "written without a correction"
            if corrected not in names:
                return before, "not in the list: %s" % names
            keys = [typed, "{W}", "{W}", "{SP}"]
            keys += ["{SP}"] * (names.index(corrected) - 1)
        else:
            n, block = cut
            shown = run(client, model, scratch, [typed, "{W}", "{W}"])
            before = last_preedit(shown)
            probe = run(client, model, scratch,
                        [typed, "{W}", "{W}"] + ["{SL}"] * n + ["{W}", "{SP}"])
            names = []
            for c in re.findall(r"candidates=CONVERSION\(\d+\) \[(.*)\]",
                                probe)[-1:]:
                names = [x.lstrip("*") for x in c.split(" ")]
            if block not in names:
                return before, "not in the block's list: %s" % names
            # The first Space chooses the first (the star may be elsewhere).
            starred = [x for x in re.findall(r"\[(.*)\]", probe.splitlines()[-1])]
            keys = [typed, "{W}", "{W}"] + ["{SL}"] * n + ["{W}", "{SP}"]
            selected = 0
            m = re.findall(r"\*(\S+)", probe)
            if m and m[-1] in names:
                selected = names.index(m[-1])
            keys += ["{SP}"] * ((names.index(block) - selected) % len(names))
    finally:
        shutil.rmtree(scratch, ignore_errors=True)
    run(client, model, profile, keys + ["{E}"] + SETTLE)
    return before, "corrected"


def probe(client, model, profile, typed):
    scratch = tempfile.mkdtemp()
    try:
        for f in os.listdir(profile):
            if f.endswith(".db"):
                shutil.copy(os.path.join(profile, f), scratch)
        return last_preedit(run(client, model, scratch,
                                [typed, "{W}", "{W}", "{W}"]))
    finally:
        shutil.rmtree(scratch, ignore_errors=True)


def main():
    client, models = sys.argv[1], sys.argv[2:]
    only = os.environ.get("SCENARIO", "")
    for model in models:
        name = os.path.basename(model)
        for title, corrections, probes in SCENARIOS:
            if only not in title:
                continue
            print("=== %s: %s" % (name, title))
            with tempfile.TemporaryDirectory() as profile:
                for typed, corrected, cut in corrections:
                    before, how = correct(client, model, profile, typed,
                                          corrected, cut)
                    print("  correction %s: shown %s -> %s (%s)" %
                          (typed, before, corrected, how))
                    for line in entries(profile):
                        print("    " + line)
                for typed in probes:
                    print("  probe %s => %s" %
                          (typed, probe(client, model, profile, typed)))


if __name__ == "__main__":
    main()
