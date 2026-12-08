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

"""A trailing unconfirmed n (shinbun, anpan, bonbon) cut off as a block of its
own (Shift+Left) stays what it is, however long the model works on it (it
once came back as a kanji: the query had the full-width n), and the function
keys act on the block the caret is at (form_layer.md section 6):

  e2e_pending_n.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]
"""

import os
import re
import subprocess
import sys
import tempfile

WORDS = ["shinbun", "anpan", "bonbon"]
W = ["{W}"] * 3


def run(client, model, keys):
    with tempfile.TemporaryDirectory() as profile:
        env = dict(os.environ)
        env["MOZC_ZENZ_MODEL"] = model
        env.setdefault("MOZC_ZEN_DATA_DIR", "/usr/share/mozc-zen")
        out = subprocess.run(
            [client, "--profile=" + profile, "--key_interval_ms=300"] + keys,
            env=env, capture_output=True, text=True, timeout=900)
    return out.stdout + out.stderr


def blocks(out, key):
    return [m.split("|") for m in
            re.findall(r"key '%s'(?: \d+ms)? preedit=\[(.*?)\]" % key, out)]


def main():
    client, models = sys.argv[1], sys.argv[2:]
    failed = 0
    for model in models:
        name = os.path.basename(model)
        for word in WORDS:
            out = run(client, model,
                      [word] + W + ["{SL}"] + W * 3 +
                      ["{F6}", "{F7}", "{F8}", "{R}", "{F6}", "{F7}", "{F8}"])
            waited = blocks(out, "W")
            last_blocks = [b[-1] for b in waited if len(b) == 2]
            events = re.findall(
                r"key '(F6|F7|F8)'(?: \d+ms)? preedit=\[(.*?)\]", out)
            f = [(k, p.split("|")) for k, p in events if "|" in p]
            ok = bool(last_blocks) and all(b == "ｎ" for b in last_blocks)
            # After Right the pending n is the block: ん, ン, ﾝ.
            tail = [b[-1] for _, b in f][-3:]
            ok = ok and tail == ["ん", "ン", "ﾝ"]
            print("%s %s %s: last block while waiting %s, F6-F8 on it %s" % (
                "PASS" if ok else "FAIL", name, word,
                sorted(set(last_blocks)), tail))
            failed += 0 if ok else 1
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
