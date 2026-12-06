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

"""A correction made once sticks, with the real engine and a real model
(zenz_learning.md §2, §6; the sentences users reported):

  e2e_kana_kanji.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]

For each model and sentence: the reading is typed, shown as the engine
shows it; the candidate of the list of the whole that is the corrected
sentence is chosen (Space) and committed; then the learning alone (the
zen_learning.db of that run, in a profile with no Mozc history) is asked
again: the reading typed in a new process must be shown as corrected, with
no part of it left in kana. A model that writes the corrected sentence
itself passes without a correction (reported as such).

ZEN_CLIENT_MAIN is zen/zen_client_main (bazel build //zen:zen_client_main);
MOZC_ZEN_DATA_DIR is /usr/share/mozc-zen if not set.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

CASES = [
    # (typed, corrected)
    ("raibukanakanjihenkann", "ライブかな漢字変換"),
    ("AIniyorujidoukanakanjihenkann", "AIによる自動かな漢字変換"),
]

# The waits after the commit let the learning measure its gap and write.
SETTLE = ["{W}"] * 12


def run(client, model, profile, keys):
    env = dict(os.environ)
    env["MOZC_ZENZ_MODEL"] = model
    env.setdefault("MOZC_ZEN_DATA_DIR", "/usr/share/mozc-zen")
    out = subprocess.run(
        [client, "--profile=" + profile, "--key_interval_ms=300"] + keys,
        env=env, capture_output=True, text=True, timeout=600)
    return out.stdout + out.stderr


def last_preedit(output):
    shown = re.findall(r"key 'W' preedit=\[(.*?)\]", output)
    return shown[-1] if shown else None


def main():
    client, models = sys.argv[1], sys.argv[2:]
    failed = 0
    for model in models:
        name = os.path.basename(model)
        for typed, corrected in CASES:
            with tempfile.TemporaryDirectory() as first:
                # What the model shows, and the list of the whole.
                listing = run(client, model, first,
                              [typed, "{W}", "{W}", "{SP}", "{ESC}"])
                before = last_preedit(listing)
                candidates = re.findall(r"candidates=PREDICTION\(\d+\) \[(.*)\]",
                                        listing)
                if before == corrected:
                    print("PASS %s %s: written without a correction" %
                          (name, corrected))
                    continue
                names = [c.lstrip("*") for c in candidates[-1].split(" ")] \
                    if candidates else []
                if corrected not in names:
                    print("FAIL %s %s: not in the list of the whole: %s" %
                          (name, corrected, names))
                    failed += 1
                    continue
            with tempfile.TemporaryDirectory() as first:
                keys = [typed, "{W}", "{W}", "{SP}"]
                keys += ["{SP}"] * (names.index(corrected) - 1)
                run(client, model, first, keys + ["{E}"] + SETTLE)
                db = os.path.join(first, "zen_learning.db")
                if not os.path.exists(db):
                    print("FAIL %s %s: shown %s, the correction was not "
                          "learned (no zen_learning.db)" %
                          (name, corrected, before))
                    failed += 1
                    continue
                with tempfile.TemporaryDirectory() as second:
                    shutil.copy(db, second)
                    again = last_preedit(
                        run(client, model, second,
                            [typed, "{W}", "{W}", "{W}"]))
            if again == corrected:
                print("PASS %s %s: shown %s, corrected once" %
                      (name, corrected, before))
            else:
                print("FAIL %s %s: shown %s, after the correction %s" %
                      (name, corrected, before, again))
                failed += 1
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
