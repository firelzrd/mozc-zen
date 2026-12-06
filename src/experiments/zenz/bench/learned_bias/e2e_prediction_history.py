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

"""What the model wrote and the user committed unchanged is shown by Tab
(prediction) from the second commit, as a whole sentence, and never changes
the conversion (prediction_history.md §2.3), with the real engine and a real
model:

  e2e_prediction_history.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]

For each model and sentence, in one profile (a new process per commit, as the
user restarts the engine): the reading is typed and committed (Enter) once:
the head of the reading and Tab must not offer the sentence; committed a
second time: it must; and the reading typed again must be shown exactly as
the model wrote it before (the conversion is unchanged).

ZEN_CLIENT_MAIN is zen/zen_client_main (bazel build //zen:zen_client_main);
MOZC_ZEN_DATA_DIR is /usr/share/mozc-zen if not set.
"""

import os
import re
import subprocess
import sys
import tempfile

CASES = [
    # (typed, head typed before Tab)
    ("kyouhaiitenkidesune", "kyouha"),
    ("watashinonamaehananakadesu", "watashino"),
    # More than 16 characters of reading.
    ("kyouhaiitenkidesuneasitamoameda", "kyouhaii"),
]

COMMIT = ["{W}", "{W}", "{E}", "{W}", "{W}", "{W}"]


def run(client, model, profile, keys):
    env = dict(os.environ)
    env["MOZC_ZENZ_MODEL"] = model
    env.setdefault("MOZC_ZEN_DATA_DIR", "/usr/share/mozc-zen")
    out = subprocess.run(
        [client, "--profile=" + profile, "--key_interval_ms=300"] + keys,
        env=env, capture_output=True, text=True, timeout=600)
    return out.stdout + out.stderr


def shown_and_committed(output):
    shown = re.findall(r"key 'W' preedit=\[(.+?)\]", output)
    committed = re.findall(r"committed=\[(.*?)\]", output)
    return (shown[0] if shown else None, committed[-1] if committed else None)


def tab_candidates(output):
    found = re.findall(r"candidates=PREDICTION\(\d+\) \[(.*)\]", output)
    return [c.lstrip("*") for c in found[-1].split(" ")] if found else []


def main():
    client, models = sys.argv[1], sys.argv[2:]
    failed = 0
    for model in models:
        name = os.path.basename(model)
        for typed, head in CASES:
            with tempfile.TemporaryDirectory() as profile:
                first = run(client, model, profile, [typed] + COMMIT)
                shown, sentence = shown_and_committed(first)
                if not sentence:
                    print("FAIL %s %s: nothing committed" % (name, typed))
                    failed += 1
                    continue
                once = tab_candidates(
                    run(client, model, profile, [head, "{W}", "{T}", "{W}"]))
                run(client, model, profile, [typed] + COMMIT)
                twice = tab_candidates(
                    run(client, model, profile, [head, "{W}", "{T}", "{W}"]))
                again = run(client, model, profile, [typed, "{W}", "{W}"])
                shown_again, _ = shown_and_committed(again)
            problems = []
            if sentence in once:
                problems.append("offered after one commit")
            if sentence not in twice:
                problems.append("not offered after two commits: %s" % twice)
            if shown_again != shown:
                problems.append("conversion changed: %s -> %s" %
                                (shown, shown_again))
            if problems:
                print("FAIL %s %s: %s" % (name, sentence, "; ".join(problems)))
                failed += 1
            else:
                print("PASS %s %s" % (name, sentence))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
