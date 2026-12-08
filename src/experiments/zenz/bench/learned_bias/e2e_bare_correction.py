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

"""A correction of a bare reading sticks (form_layer.md section 14), a kanji
word chosen from the Space list, with the real engine and a real model:

  e2e_bare_correction.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]
"""

import os
import re
import subprocess
import sys
import tempfile

W8 = ["{W}"] * 8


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
        def committed(n, profile):
            out = run(client, model, profile,
                      ["kisha"] + W8 + ["{SP}"] * n + W8 + ["{E}"] + W8 * 4)
            return (re.findall(r"committed=\[(.*?)\]", out) or [""])[-1]

        with tempfile.TemporaryDirectory() as profile:
            top = committed(0, profile)
        chosen, shown = [""], [None]
        for n in range(2, 6):  # the n-th candidate of the list: a kanji word
            with tempfile.TemporaryDirectory() as profile:
                c = committed(n, profile)
                if c == top or not re.search("[\u4e00-\u9fff]", c):
                    continue
                again = run(client, model, profile, ["kisha"] + W8 * 2)
                shown = re.findall(r"key 'W' preedit=\[(.*?)\]", again)
                chosen = [c]
                break
        ok = bool(chosen) and bool(shown) and shown[-1] == chosen[-1]
        print("%s %s: chose %s, again %s" % (
            "PASS" if ok else "FAIL", name, chosen[-1:], shown[-1:]))
        failed += 0 if ok else 1
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
