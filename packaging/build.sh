#!/bin/bash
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

# Build Mozc Zen packages for this system.
#
#   packaging/build.sh deb|rpm|arch OUT_DIR
#
# Downloads go to $MOZC_ZEN_CACHE (default ~/.cache/mozc-zen-build).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
FORMAT=${1:?usage: build.sh deb|rpm|arch OUT_DIR}
OUT=${2:?usage: build.sh deb|rpm|arch OUT_DIR}
C=${MOZC_ZEN_CACHE:-$HOME/.cache/mozc-zen-build}
"$HERE/fetch.sh" "$C"
ST="$C/stage-$(. /etc/os-release && echo "$ID$VERSION_ID")"
"$HERE/stage.sh" "$C" "$ST"
case "$FORMAT" in
  deb) "$HERE/deb.sh" "$ST" "$OUT" ;;
  rpm) "$HERE/rpm.sh" "$ST" "$OUT" ;;
  arch) "$HERE/arch.sh" "$ST" "$OUT" ;;
  *) echo "unknown format: $FORMAT" >&2; exit 1 ;;
esac
