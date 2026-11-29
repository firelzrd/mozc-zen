# Copyright 2010-2021, Google Inc.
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
#     * Neither the name of Google Inc. nor the names of its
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

"""Locations shared by the evaluation scripts.

Large files (models, data, built zenz tools) live outside the repository in
$MOZC_LIVE_EXP (default ~/.cache/mozc-live-exp); see ../README.md.
"""
import os

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.abspath(os.path.join(HERE, "..", ".."))
WORK = os.environ.get("MOZC_LIVE_EXP", os.path.expanduser("~/.cache/mozc-live-exp"))

BEAM = os.path.join(WORK, "bin", "zenz_beam")
MOZC_EVAL = os.path.join(SRC, "bazel-bin", "experiments", "live", "mozc_eval_main")
LIVE_EXP = os.path.join(SRC, "bazel-bin", "experiments", "live", "live_exp_main")
MOZC_DATA = os.path.join(SRC, "bazel-bin", "data_manager", "oss", "mozc.data")
AJIMEE = os.path.join(WORK, "data", "ajimee.json")
RESULTS = os.path.join(WORK, "results")

ZENZ = {
    "zenz-v3.2-xsmall": (os.path.join(WORK, "models/xsmall/zenz-v3.2-xsmall-Q5_K_M.gguf"), {}),
    "zenz-v3.2-small": (os.path.join(WORK, "models/small/zenz-v3.2-small-Q5_K_M.gguf"), {}),
    "zenz-v2.5-medium": (os.path.join(WORK, "models/zenz-v2.5-medium-q8_0.gguf"), {"ZENZ_V2": "1"}),
}
# Short names used by short_eval.py / span_gate.py.
SHORT = {"xsmall": ZENZ["zenz-v3.2-xsmall"][0], "small": ZENZ["zenz-v3.2-small"][0]}
