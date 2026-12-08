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

"""The context tree (zenz_learning.md, stage 3), with the real engine and a
real model: corrections of one reading that differ only by their contexts,
in either order, the context being near (the reading right after) or far
(a content word beyond the 12 characters the right context keeps), and a
generalisation to another sentence with the same content word:

  e2e_context_tree.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]

Each scenario makes its corrections one after the other in a fresh profile
(measure_learning.correct), then probes: a probe passes when what is shown
starts with the expected text. Prints PASS/FAIL per probe; exits 1 on any
FAIL. MOZC_ZEN_DATA_DIR is /usr/share/mozc-zen if not set.
"""

import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import measure_learning as ml  # noqa: E402

# ほんこん + a tail: the correction cuts the tail off (Shift+Left n times,
# n the tail's length in characters) and chooses `block` for ほんこん.
FAR_COMMON = "kinounomaenimitaanoomoshiroi"  # 14+ characters in the reading
FAR_COMMON_KANA = "きのうのまえにみたあのおもしろい"

N = "honkonhaiigeininn"
M = "honkonhaiimachi"
FN = "honkonha" + FAR_COMMON + "geininn"
FM = "honkonha" + FAR_COMMON + "machi"
TN, TM = "はいいげいにん", "はいいまち"
FTN = "は" + FAR_COMMON_KANA + "げいにん"
FTM = "は" + FAR_COMMON_KANA + "まち"

# Corrections: (typed, block chosen for ほんこん, the reading after it).
# Probes: (typed, what must be shown first). The model may write 街 in
# kana: only the part up to the particle is checked.
SCENARIOS = [
    ("near: ホンコン at 芸人, fixed to 香港 at 街",
     [(N, "ホンコン", TN), (M, "香港", TM)],
     [(N, "ホンコンは"), (M, "香港は")]),
    ("near: 香港 kept at 街, ホンコン at 芸人, 街 fixed to 香港 again",
     [(M, "香港", TM), (N, "ホンコン", TN), (M, "香港", TM)],
     [(M, "香港は"), (N, "ホンコンは")]),
    ("far: ホンコン at 芸人, fixed to 香港 at 街 (only a word beyond 12 "
     "characters tells)",
     [(FN, "ホンコン", FTN), (FM, "香港", FTM)],
     [(FN, "ホンコンは"), (FM, "香港は")]),
    ("far: 香港 kept at 街, ホンコン at 芸人, 街 fixed to 香港 again",
     [(FM, "香港", FTM), (FN, "ホンコン", FTN), (FM, "香港", FTM)],
     [(FM, "香港は"), (FN, "ホンコンは")]),
    ("bag of words: the same content words in other sentences",
     [(FN, "ホンコン", FTN), (FM, "香港", FTM)],
     [("honkonhaasakaranogeininn", "ホンコンは"),
      ("honkonhaasakaranomachi", "香港は"),
      ("honkonhageininnnoyouna", "ホンコンは")]),
]


def cut_of(tail):
    return (len(tail), None)


def main():
    client, models = sys.argv[1], sys.argv[2:]
    only = os.environ.get("SCENARIO", "")
    failed = 0
    for model in models:
        name = os.path.basename(model)
        for title, corrections, probes in SCENARIOS:
            if only not in title:
                continue
            print("=== %s: %s" % (name, title))
            with tempfile.TemporaryDirectory() as profile:
                for typed, block, tail in corrections:
                    before, how = ml.correct(client, model, profile, typed,
                                             block, (len(tail), block))
                    print("  correction %s -> %s: shown %s (%s)" %
                          (typed, block, before, how))
                if os.environ.get("VERBOSE"):
                    for line in ml.entries(profile):
                        print("    " + line)
                for typed, expected in probes:
                    shown = ml.probe(client, model, profile, typed)
                    ok = shown is not None and shown.startswith(expected)
                    failed += not ok
                    print("  %s probe %s => %s (expected %s)" %
                          ("PASS" if ok else "FAIL", typed, shown, expected))
    print("%d probe(s) failed" % failed)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
