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

"""A prediction chosen with Tab and committed is an explicit act the model
learns from (prediction_history.md section 2.9), with the real engine and a
real model: きしゃ is shown 記者; the second candidate of Tab's list is chosen
and committed; the baseline for its reading is the model's own conversion
(記者), the surface differs, so the correction is learned and the reading
typed again is shown as the chosen one. Choosing what the model writes
itself learns nothing: the reading typed again is unchanged.

  e2e_tab_learning.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]
"""

import os
import re
import subprocess
import sys
import tempfile

W = ["{W}"]


def run(client, model, profile, keys):
    env = dict(os.environ)
    env["MOZC_ZENZ_MODEL"] = model
    env.setdefault("MOZC_ZEN_DATA_DIR", "/usr/share/mozc-zen")
    out = subprocess.run(
        [client, "--profile=" + profile, "--key_interval_ms=300"] + keys,
        env=env, capture_output=True, text=True, timeout=900)
    return out.stdout + out.stderr


def main():
    client, models = sys.argv[1], sys.argv[2:]
    failed = 0
    for model in models:
        name = os.path.basename(model)
        with tempfile.TemporaryDirectory() as profile:
            first = run(client, model, profile, ["kisha"] + W * 3)
            shown = (re.findall(r"preedit=\[(.*?)\] candidates=SUGGESTION",
                                first) or [""])[-1]
            shown = (re.findall(r"refreshed \+\d+ms preedit=\[(.*?)\]",
                                first) or [shown])[-1]
            # Tab: the list; Tab again: the second candidate; Enter.
            tab = run(client, model, profile,
                      ["kisha"] + W * 2 + ["{T}"] + W + ["{T}"] + W +
                      ["{E}"] + W * 6)
            chosen = (re.findall(r"committed=\[(.*?)\]", tab) or [""])[-1]
            # The background comparison and the table take a moment: typed
            # again in the same profile (the next run of the client).
            again = run(client, model, profile, ["kisha"] + W * 6)
            after = (re.findall(r"refreshed \+\d+ms preedit=\[(.*?)\]",
                                again) or
                     re.findall(r"preedit=\[(.*?)\] candidates=SUGGESTION",
                                again) or [""])[-1]
        ok = bool(chosen) and chosen != shown and after == chosen
        print("%s %s: shown %s, chose %s with Tab, again %s" % (
            "PASS" if ok else "FAIL", name, shown, chosen, after))
        failed += 0 if ok else 1
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
