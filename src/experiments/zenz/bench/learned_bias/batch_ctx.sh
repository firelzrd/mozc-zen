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

# The learned bias on ctx_cases.tsv (zenz_learning.md §8.3) and the check
# that without entries the outputs are the same to the last bit (§8.2 on
# this set), on the CPU:
#   batch_ctx.sh [MODEL]
# in $LB_WORK (default /tmp/lb), where learned_bias_eval is built as
# ./lbe (MAIN=learned_bias_eval.cc build.sh LLAMA_PREFIX $LB_WORK/lbe).
# If ./lbe_old is there too, built with -DLEARNED_BIAS_EVAL_NONE_ONLY from
# the sources before the learned bias, its outputs are compared as well.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
export LB_WORK=${LB_WORK:-/tmp/lb}
cd "$LB_WORK"
M=${1:-/home/user/.cache/mozc-live-exp/models/small/zenz-v3.2-small-Q5_K_M.gguf}
L=/home/user/.cache/mozc-zen-build/cpu.lock
# learned_bias_eval's backend and threads (e.g. "--gpu --threads=2").
LBE_FLAGS=${LBE_FLAGS:---threads=4}
python3 "$HERE/ctxeval.py" make
run() {
  flock -o $L nice -n 19 ./lbe "$M" d/ctx_in.tsv d/ctx_entries.tsv --bias="$1" --beam=5 $LBE_FLAGS \
    2> "d/ctx_$1.err" > "d/ctx_$1.out"
  echo "$1 done"
}
for mode in none empty nomatch entries; do run $mode; done
# The entries with the trigger forced off: what the trigger does.
flock -o $L nice -n 19 ./lbe "$M" d/ctx_in.tsv d/ctx_entries_notrigger.tsv --bias=entries $LBE_FLAGS \
  --beam=5 2> d/ctx_notrigger.err > d/ctx_notrigger.out
echo "notrigger done"
# The same outputs and scores without entries (the mode column aside).
cut -f1,3- d/ctx_none.out > d/ctx_none.cut
for mode in empty nomatch; do
  cut -f1,3- "d/ctx_$mode.out" > "d/ctx_$mode.cut"
  if cmp -s d/ctx_none.cut "d/ctx_$mode.cut"; then
    echo "$mode: identical to none"
  else
    echo "$mode: DIFFERS from none"
  fi
done
if [ -x ./lbe_old ]; then
  flock -o $L nice -n 19 ./lbe_old "$M" d/ctx_in.tsv d/ctx_entries.tsv --bias=none $LBE_FLAGS \
    --beam=5 2> d/ctx_old.err | cut -f1,3- > d/ctx_old.cut
  if cmp -s d/ctx_none.cut d/ctx_old.cut; then
    echo "before the learned bias: identical to none"
  else
    echo "before the learned bias: DIFFERS from none"
  fi
fi
python3 "$HERE/ctxeval.py" score d/ctx_none.out d/ctx_entries.out
echo "## without the trigger"
python3 "$HERE/ctxeval.py" score d/ctx_none.out d/ctx_notrigger.out
