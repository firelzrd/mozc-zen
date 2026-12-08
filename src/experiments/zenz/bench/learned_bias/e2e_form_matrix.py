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

"""The settings matrix of the form layer (form_layer.md section 9) with the
real engine and a real model: for the group of the digits, each
preedit_character_form x conversion_character_form (FULL_WIDTH, HALF_WIDTH,
LAST_FORM; the last form of the digits is half-width until the user has
chosen another), the reading is typed and Space is pressed:

  e2e_form_matrix.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]

The form of the typed digits (the preedit) follows the preedit rule; the
whole-sentence candidates of the Space list have both widths of the digits,
and the one the conversion rule gives comes first of the two.
"""

import itertools
import os
import re
import subprocess
import sys
import tempfile

FULL, HALF, LAST = 1, 0, 2
NAMES = {FULL: "FULL", HALF: "HALF", LAST: "LAST"}
W8 = ["{W}"] * 8


def varint(n):
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)


def rule(group, preedit, conversion):
    g = group.encode()
    msg = (b"\x0a" + varint(len(g)) + g + b"\x10" + varint(preedit) +
           b"\x18" + varint(conversion))
    return b"\xb2\x03" + varint(len(msg)) + msg  # field 54, length-delimited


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
        for preedit, conversion in itertools.product((FULL, HALF),
                                                     (FULL, HALF, LAST)):
            with tempfile.TemporaryDirectory() as profile:
                with open(os.path.join(profile, "config1.db"), "wb") as f:
                    f.write(rule("0", preedit, conversion))
                out = run(client, model, profile,
                          ["3ninde100enn"] + W8 + ["{SP}"])
            typed = re.findall(r"key '3' \S+ preedit=\[(.*?)\]", out)
            lists = re.findall(r"key 'SP' \S+ preedit=\[(.*?)\] candidates=\w+\(\d+\) \[(.*)\]", out)
            label = "%s preedit=%s conversion=%s" % (
                name, NAMES[preedit], NAMES[conversion])
            want_typed = "３" if preedit == FULL else "3"
            first_full = conversion == FULL
            ok = bool(typed) and typed[0].startswith(want_typed)
            ok = ok and bool(lists) and "３人で１００円" in lists[-1][1] and \
                "3人で100円" in lists[-1][1]
            if ok:
                text = lists[-1][1]
                pos_full = text.index("３人で１００円")
                pos_half = text.index("3人で100円")
                ok = (pos_full < pos_half) == first_full
            print("%s %s: typed %s, list %s" % (
                "PASS" if ok else "FAIL", label, typed[:1],
                lists[-1][1][:80] if lists else None))
            failed += 0 if ok else 1
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
