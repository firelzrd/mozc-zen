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
# OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

# User dictionary words as learned bias entries (dicteval.py): the
# synthetic dict_words.tsv without the bias, with it, and with the kinds
# swapped, greedy, niced; the words apply where Mozc's conversion of the
# case has a segment of their reading (zenz::MozcSegment), from
# //zen/learning:mozc_user_word_spans_main ($SPANS_TOOL, built):
#   batch_dict.sh [MODEL]
# in $LB_WORK, with ./lbe as for batch_ctx.sh.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
export LB_WORK=${LB_WORK:-/tmp/lb}
cd "$LB_WORK"
M=${1:-/home/user/.cache/mozc-live-exp/models/small/zenz-v3.2-small-Q5_K_M.gguf}
L=/home/user/.cache/mozc-zen-build/cpu.lock
# learned_bias_eval's backend and threads (e.g. "--gpu --threads=2").
LBE_FLAGS=${LBE_FLAGS:---threads=4}
SPANS_TOOL=${SPANS_TOOL:-$HERE/../../../../bazel-bin/zen/learning/mozc_user_word_spans_main}
python3 "$HERE/dicteval.py" make
# Mozc's segments of each case, with the words as its user dictionary.
SPANS_SEGMENTS=1 nice -n 19 "$SPANS_TOOL" "$HERE/dict_words.tsv" d/dict_in.tsv \
  2>&1 >/dev/null | grep '^seg' | cut -f2-4 > d/dict_segments.tsv
run() {
  flock -o $L nice -n 19 ./lbe "$M" d/dict_in.tsv "$2" --bias="$3" --no-beam \
    --segments=d/dict_segments.tsv $LBE_FLAGS 2> "d/dict_$1.err" > "d/dict_$1.out"
  echo "$1 done"
}
run none d/dict_entries.tsv none
run on d/dict_entries.tsv entries
run swapped d/dict_entries_swapped.tsv entries
run high d/dict_entries_high.tsv entries
python3 "$HERE/dicteval.py" score d/dict_none.out d/dict_on.out d/dict_swapped.out
echo "== all of high priority (zenz_learning.md §7.5)"
python3 "$HERE/dicteval.py" score d/dict_none.out d/dict_high.out
