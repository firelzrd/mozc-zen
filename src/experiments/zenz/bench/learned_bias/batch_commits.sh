#!/bin/bash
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

# zenz's learning end to end on ctx_cases.tsv (zenz_learning.md §2-§6,
# §8.3): each entry is learned from a commit that corrects zenz's
# conversion of its sentence (the entry's original where zenz wrote
# otherwise) as the engine learns it (zen/learning:commit_entries_main:
# the correction detected, classified with the OSS data set's dictionary,
# stored), then the tests are converted with what was learned:
#   batch_commits.sh COMMIT_ENTRIES [MODEL]
# in $LB_WORK (default /tmp/lb), where learned_bias_eval is built as ./lbe
# (see batch_ctx.sh); COMMIT_ENTRIES is the bazel-built
# commit_entries_main.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
export LB_WORK=${LB_WORK:-/tmp/lb}
cd "$LB_WORK"
COMMIT_ENTRIES=$1
M=${2:-/home/user/.cache/mozc-live-exp/models/small/zenz-v3.2-small-Q5_K_M.gguf}
L=/home/user/.cache/mozc-zen-build/cpu.lock
# learned_bias_eval's backend and threads (e.g. "--gpu --threads=2").
LBE_FLAGS=${LBE_FLAGS:---threads=4}
python3 "$HERE/ctxeval.py" make
python3 "$HERE/ctxeval.py" learn
# zenz's conversions of the sentences the entries are learned in.
flock -o $L nice -n 19 ./lbe "$M" d/ctx_learn_in.tsv /dev/null --bias=none --no-beam $LBE_FLAGS \
  2> d/ctx_learn.err > d/ctx_learn.out
python3 "$HERE/ctxeval.py" commits d/ctx_learn.out
"$COMMIT_ENTRIES" d/ctx_commits.tsv > d/ctx_commit_entries_e.tsv 2> d/ctx_commit_entries.err
tail -1 d/ctx_commit_entries.err
python3 "$HERE/ctxeval.py" scope d/ctx_commit_entries_e.tsv
if [ ! -s d/ctx_none.out ]; then
  flock -o $L nice -n 19 ./lbe "$M" d/ctx_in.tsv /dev/null --bias=none --beam=5 $LBE_FLAGS \
    2> d/ctx_none.err > d/ctx_none.out
fi
flock -o $L nice -n 19 ./lbe "$M" d/ctx_in.tsv d/ctx_commit_entries.tsv --bias=entries --beam=5 \
  $LBE_FLAGS 2> d/ctx_commits.err > d/ctx_commits.out
python3 "$HERE/ctxeval.py" score d/ctx_none.out d/ctx_commits.out
