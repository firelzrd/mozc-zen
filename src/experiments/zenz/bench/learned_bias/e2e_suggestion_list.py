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

"""The suggestions shown while typing and Tab's list are one list (Tab goes on
from them), and the display is not replaced by an entry of the user history
(zenz_learning.md section 0), with the real engine and a real model:

  e2e_suggestion_list.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]

For each model and sentence, in one profile (a new process per commit): the
sentence is typed and committed twice (what the model wrote is recorded as
prediction-only entries from the second commit, prediction_history.md 2.3).
Then the head of the sentence is typed: the suggestions shown while typing
must contain the entries the history has (the beginning of the sentence), and
Tab's list must start with exactly those suggestions, in the same order; and
the reading typed in full must be shown exactly as the model wrote it the
first time (the display is the first result that is not from the history).

ZEN_CLIENT_MAIN is zen/zen_client_main (bazel build //zen:zen_client_main);
MOZC_ZEN_DATA_DIR is /usr/share/mozc-zen if not set.
"""

import os
import re
import subprocess
import sys
import tempfile

CASES = [
    # (typed, head within the first segment, head that goes on)
    ("kyouhaasakaraamegahuttesitanodekasawomotteitta", "kyou", "kyouhaasa"),
    ("watashinonamaehanakanodesuyoroshikuonegaishimasu", "watashi",
     "watashinona"),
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


def last_list(output, category):
    found = re.findall(r"candidates=%s\(\d+\) \[(.*?)\]" % category, output)
    if not found:
        return []
    return [c.lstrip("*") for c in found[-1].split(" ") if c]


def main():
    client, models = sys.argv[1], sys.argv[2:]
    failed = 0
    for model in models:
        name = os.path.basename(model)
        for typed, head_in, head_across in CASES:
            with tempfile.TemporaryDirectory() as profile:
                first = run(client, model, profile, [typed] + COMMIT)
                shown, sentence = shown_and_committed(first)
                if not sentence:
                    print("FAIL %s %s: nothing committed" % (name, typed))
                    failed += 1
                    continue
                run(client, model, profile, [typed] + COMMIT)
                lists = {}
                for head in (head_in, head_across):
                    out = run(client, model, profile,
                              [head, "{W}", "{W}", "{T}", "{W}"])
                    lists[head] = (last_list(out, "SUGGESTION"),
                                   last_list(out, "PREDICTION"))
                again = run(client, model, profile, [typed, "{W}", "{W}"])
                shown_again, _ = shown_and_committed(again)
            problems = []
            for head, (typing, tab) in lists.items():
                if not typing:
                    problems.append("%s: no suggestions while typing" % head)
                    continue
                if tab[:len(typing)] != typing:
                    problems.append("%s: Tab's list does not start with the "
                                    "typing list: %s / %s" %
                                    (head, typing, tab))
            history_entries = [c for c in lists[head_in][0]
                               if len(c) >= 2 and c != sentence and
                               sentence.startswith(c)]
            if not history_entries:
                problems.append("the history's segment is not among the "
                                "suggestions while typing: %s" %
                                lists[head_in][0])
            if shown_again != shown:
                problems.append("display changed: %s -> %s" %
                                (shown, shown_again))
            if problems:
                print("FAIL %s %s: %s" % (name, sentence, "; ".join(problems)))
                failed += 1
            else:
                print("PASS %s %s: typing %s | Tab %s" %
                      (name, sentence, lists[head_in][0], lists[head_in][1]))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
