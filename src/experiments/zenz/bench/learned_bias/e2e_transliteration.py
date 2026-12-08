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

"""F6-F10 in live conversion act on the block they are at, not on the whole
text (live_editor.md section 6), with the real engine and a real model:

  e2e_transliteration.py ZEN_CLIENT_MAIN MODEL.gguf [MODEL.gguf ...]

For each model and sentence: the reading is typed, the cut placed with
Shift+Left; F7 turns the block before the cut into the katakana of its reading
(it is shown as its reading while cut) and nothing else; F10 shows the keys
typed for it, and again in capitals; after Right (the block after the cut)
F7 turns that block into katakana (whatever the model wrote for it) and the
others stay as they were shown.

ZEN_CLIENT_MAIN is zen/zen_client_main (bazel build //zen:zen_client_main);
MOZC_ZEN_DATA_DIR is /usr/share/mozc-zen if not set.
"""

import os
import re
import subprocess
import sys
import tempfile

CASES = [
    # (typed, the reading shown before the cut, the keys typed for it)
    ("watashinonamae", "わたし", "watashi"),
    ("kyouhaasakaraamegahuttesita", "きょうは", "kyouha"),
]
CUT_FROM_END = {"watashinonamae": 4, "kyouhaasakaraamegahuttesita": 12}

# A cut inside a chunk of the composition ("ぴ|ゅ"): F8 keeps the voiced or
# semi-voiced mark with its kana, and the block after the cut does not start
# with a mark of its own.  (typed, cuts from the end, F8 before the cut, F8 of
# the block after it)
MARKS = [
    ("konpyu-ta", 3, "ｺﾝﾋﾟ", "ｭｰﾀ"),
    ("kagyuu", 2, "ｶｷﾞ", "ｭｳ"),
]

KATAKANA = re.compile(r"^[ァ-ヶー]+$")


def katakana_of(text):
    return "".join(chr(ord(c) + 0x60) if "ぁ" <= c <= "ゖ" else c
                   for c in text)


def run(client, model, profile, keys):
    env = dict(os.environ)
    env["MOZC_ZENZ_MODEL"] = model
    env.setdefault("MOZC_ZEN_DATA_DIR", "/usr/share/mozc-zen")
    out = subprocess.run(
        [client, "--profile=" + profile, "--key_interval_ms=300"] + keys,
        env=env, capture_output=True, text=True, timeout=600)
    return out.stdout + out.stderr


def preedits(output):
    """(key, segments) after every key."""
    return [(m.group(1), m.group(2).split("|")) for m in
            re.finditer(r"key '([^']+)'(?: \d+ms)? preedit=\[(.*?)\]", output)]


def after(output, key, nth=0):
    found = [segments for k, segments in preedits(output) if k == key]
    return found[nth] if len(found) > nth else None


def main():
    client, models = sys.argv[1], sys.argv[2:]
    failed = 0
    for model in models:
        name = os.path.basename(model)
        for typed, block, keys in CASES:
            n = CUT_FROM_END[typed]
            cut = ["{SL}"] * n
            with tempfile.TemporaryDirectory() as profile:
                out = run(client, model, profile,
                          [typed, "{W}", "{W}"] + cut +
                          ["{W}", "{F7}", "{W}", "{F10}", "{F10}", "{F10}",
                           "{F7}", "{R}", "{F7}", "{W}"])
            problems = []
            cut_shown = after(out, "W", 2)  # after the cut, waited
            f7 = after(out, "F7", 0)
            f10_1 = after(out, "F10", 0)
            f10_2 = after(out, "F10", 1)
            f10_3 = after(out, "F10", 2)
            f7_again = after(out, "F7", 1)
            right = after(out, "R", 0)
            f7_block = after(out, "F7", 2)
            if None in (cut_shown, f7, f10_1, f10_2, f10_3, f7_again, right,
                        f7_block):
                print("FAIL %s %s: a key's output is missing:\n%s" %
                      (name, typed, out[-1500:]))
                failed += 1
                continue
            if cut_shown[0] != block:
                problems.append("the block before the cut is %r, not %r" %
                                (cut_shown[0], block))
            if f7[0] != katakana_of(block):
                problems.append("F7: %r, not %r" % (f7[0], katakana_of(block)))
            if f7[1:] != cut_shown[1:]:
                problems.append("F7 changed the others: %s -> %s" %
                                (cut_shown[1:], f7[1:]))
            if f10_1[0] != keys:
                problems.append("F10: %r, not %r" % (f10_1[0], keys))
            if f10_2[0] != keys.upper():
                problems.append("F10 again: %r, not %r" %
                                (f10_2[0], keys.upper()))
            if f10_1[1:] != cut_shown[1:] or f10_2[1:] != cut_shown[1:]:
                problems.append("F10 changed the others")
            # F10 a third time: capitalized; F7 then shows the block as its
            # katakana again (from any script).
            if f10_3[0] != keys.capitalize():
                problems.append("F10 a third time: %r, not %r" %
                                (f10_3[0], keys.capitalize()))
            if f7_again[0] != katakana_of(block):
                problems.append("F7 after F10: %r" % f7_again[0])
            # The block after the cut: the focus moved to it; F7 turns only
            # it into katakana.
            if len(right) < 2:
                problems.append("Right: no block after the cut: %s" % right)
            elif len(f7_block) != len(right):
                problems.append("F7 changed the blocks: %s -> %s" %
                                (right, f7_block))
            else:
                changed = [i for i in range(len(right))
                           if right[i] != f7_block[i]]
                focused = 1
                if changed not in ([focused], []):
                    problems.append("F7 changed blocks %s, not only %d: %s" %
                                    (changed, focused, f7_block))
                if not KATAKANA.match(f7_block[focused]):
                    problems.append("F7 on block %d: %r is not katakana" %
                                    (focused, f7_block[focused]))
            if problems:
                print("FAIL %s %s: %s" % (name, typed, "; ".join(problems)))
                failed += 1
            else:
                print("PASS %s %s: %s -> F7 %s | F10 %s %s %s | %s -> %s" %
                      (name, typed, "|".join(cut_shown), "|".join(f7),
                       f10_1[0], f10_2[0], f10_3[0], "|".join(right),
                       "|".join(f7_block)))
    for model in models:
        name = os.path.basename(model)
        for typed, n, before, after_cut in MARKS:
            with tempfile.TemporaryDirectory() as profile:
                out = run(client, model, profile,
                          [typed, "{W}", "{W}"] + ["{SL}"] * n +
                          ["{W}", "{F8}", "{R}", "{F8}", "{W}"])
            first, second = after(out, "F8", 0), after(out, "F8", 1)
            if not first or not second or len(second) < 2:
                print("FAIL %s %s: F8 output is missing:\n%s" %
                      (name, typed, out[-1500:]))
                failed += 1
            elif first[0] != before or second[1] != after_cut:
                print("FAIL %s %s: F8 %r (not %r), after the cut %r (not %r)" %
                      (name, typed, first[0], before, second[1], after_cut))
                failed += 1
            else:
                print("PASS %s %s: F8 %s | %s" %
                      (name, typed, "|".join(first), "|".join(second)))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
