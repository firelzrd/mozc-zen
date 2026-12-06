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

"""What the model wrote and the user committed unchanged is recorded as the
user's choices are, by its segments with the links from each to the next, and
shown by Tab (prediction) from the second commit, never as a whole sentence,
and never changes the conversion (prediction_history.md section 2.3), with
the real engine and a real model:

  e2e_prediction_segments.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]

For each model and sentence, in one profile (a new process per commit, as the
user restarts the engine): the baseline is what Tab offers for the typed heads
in an empty profile; the reading is typed and committed (Enter) once: Tab
must offer nothing new; committed a second time: the head within the first
segment offers the segment, and the head that goes on into the next segment
offers the beginning of the sentence through the link (the history joins the
next segment only when the typed reading goes beyond the first one, as the
mixed conversion of Mozc does), never the whole sentence; and the reading
typed again must be shown exactly as the model wrote it before (the
conversion is unchanged).

ZEN_CLIENT_MAIN is zen/zen_client_main (bazel build //zen:zen_client_main);
MOZC_ZEN_DATA_DIR is /usr/share/mozc-zen if not set.
"""

import os
import re
import subprocess
import sys
import tempfile

CASES = [
    # (typed, head within the first segment, head that goes on into the next)
    ("kyouhaasakaraamegahuttesitanodekasawomotteitta", "kyou", "kyouhaasa"),
    ("watashinonamaehanakanodesuyoroshikuonegaishimasu", "watashi",
     "watashinona"),
]

COMMIT = ["{W}", "{W}", "{E}", "{W}", "{W}", "{W}"]
TAB = ["{W}", "{T}", "{W}"]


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
        for typed, head_in, head_across in CASES:
            with tempfile.TemporaryDirectory() as profile:
                def tab(head):
                    return tab_candidates(
                        run(client, model, profile, [head] + TAB))
                base_in, base_across = tab(head_in), tab(head_across)
                first = run(client, model, profile, [typed] + COMMIT)
                shown, sentence = shown_and_committed(first)
                if not sentence:
                    print("FAIL %s %s: nothing committed" % (name, typed))
                    failed += 1
                    continue
                once_in, once_across = tab(head_in), tab(head_across)
                run(client, model, profile, [typed] + COMMIT)
                twice_in, twice_across = tab(head_in), tab(head_across)
                again = run(client, model, profile, [typed, "{W}", "{W}"])
                shown_again, _ = shown_and_committed(again)
            problems = []
            new_once = [c for c in once_in + once_across
                        if c not in base_in + base_across]
            if new_once:
                problems.append("offered after one commit: %s" % new_once)
            # The segment: the beginning of the sentence, not offered before.
            segment = [c for c in twice_in
                       if c not in base_in and len(c) >= 2 and
                       c != sentence and sentence.startswith(c)]
            if not segment:
                problems.append("the segment is not offered after two "
                                "commits: %s" % twice_in)
            # The segment and the next one: longer than the segment.
            longest = max((len(c) for c in segment), default=0)
            joined = [c for c in twice_across
                      if c not in base_across and len(c) > longest and
                      c != sentence and sentence.startswith(c)]
            if not joined:
                problems.append("the beginning of the sentence is not offered "
                                "through the link after two commits: %s" %
                                twice_across)
            if sentence in twice_in + twice_across:
                problems.append("the whole sentence is offered")
            if shown_again != shown:
                problems.append("conversion changed: %s -> %s" %
                                (shown, shown_again))
            if problems:
                print("FAIL %s %s: %s" % (name, sentence, "; ".join(problems)))
                failed += 1
            else:
                print("PASS %s %s: segment %s, joined %s" %
                      (name, sentence, segment, joined))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
