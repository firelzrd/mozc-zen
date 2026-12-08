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

"""A voice result with the real engine and a real model, the recognition
injected as spoken text (the client's "[text]"; no audio): the text as
recognized is read back to a reading, divided into blocks (bunsetsu), a user
dictionary word is put on its reading, the text as recognized stays the
first candidate of its block (the ASR surface kept), and Latin letters in the
result stay as they were recognized (docs/design_doc/voice_segments.md).

  e2e_voice_segments.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]
"""

import os
import re
import subprocess
import sys
import tempfile

W = ["{W}"]


def varint(n):
    out = b""
    while True:
        b = n & 0x7F
        n >>= 7
        out += bytes([b | (0x80 if n else 0)])
        if not n:
            return out


def field(number, payload):
    return varint(number << 3 | 2) + varint(len(payload)) + payload


def user_dictionary(words):
    """A user_dictionary.db (UserDictionaryStorage) with `words`."""
    entries = b""
    for key, value in words:
        entry = (field(1, key.encode()) + field(2, value.encode()) +
                 varint(5 << 3) + varint(1))  # pos: NOUN
        entries += field(4, entry)
    dictionary = varint(1 << 3) + varint(1) + varint(2 << 3) + varint(1) + \
        field(3, b"e2e") + entries
    return field(2, dictionary)


def run(client, model, profile, keys):
    env = dict(os.environ)
    env["MOZC_ZENZ_MODEL"] = model
    env.setdefault("MOZC_ZEN_DATA_DIR", "/usr/share/mozc-zen")
    out = subprocess.run(
        [client, "--profile=" + profile, "--key_interval_ms=300"] + keys,
        env=env, capture_output=True, text=True, timeout=900)
    return out.stdout + out.stderr


def last_preedit(out, key):
    return (re.findall(r"key '%s'[^\n]*? preedit=\[(.*?)\]" % key, out) or
            [""])[-1]


def main():
    client, models = sys.argv[1], sys.argv[2:]
    failed = 0
    for model in models:
        name = os.path.basename(model)
        results = []
        # Latin letters stay as recognized, with the blocks and the ASR
        # surface (the first candidate of the block).
        with tempfile.TemporaryDirectory() as profile:
            out = run(client, model, profile,
                      ["[今日はiPhoneを買って来た]"] + W * 3 + ["{R}"] + W +
                      ["{SP}"] + W)
            shown = last_preedit(out, "R")
            results.append(("Latin kept", "iPhone" in shown, shown))
            results.append(("blocks", shown.count("|") >= 2, shown))
            cand = (re.findall(r"candidates=CONVERSION\(\d+\) \[(.*?)\]",
                               out) or [""])[-1]
            results.append(("ASR surface first",
                            cand.lstrip("*").startswith("今日は"), cand))
        # A user dictionary word is put on its reading; the recognized
        # surface stays in the list.
        with tempfile.TemporaryDirectory() as profile:
            with open(os.path.join(profile, "user_dictionary.db"), "wb") as f:
                f.write(user_dictionary([("きしゃ", "貴社")]))
            out = run(client, model, profile,
                      ["[記者が来た]"] + W * 3 + ["{R}"] + W + ["{SP}"] + W)
            shown = last_preedit(out, "R")
            results.append(("user word put on", "貴社" in shown, shown))
            cand = (re.findall(r"candidates=CONVERSION\(\d+\) \[(.*?)\]",
                               out) or [""])[-1]
            results.append(("ASR surface in the list", "記者" in cand, cand))
        for what, ok, detail in results:
            print("%s %s: %s [%s]" % ("PASS" if ok else "FAIL", name, what,
                                      detail))
            failed += 0 if ok else 1
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
