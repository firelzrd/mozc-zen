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

# Experiment D: record the key events fcitx5 delivers to the engine
# (press / release / auto-repeat) for the Space key, then restore fcitx5.
set -u
DIR=$(cd "$(dirname "$0")" && pwd)
LOG="${MOZC_LIVE_EXP:-$HOME/.cache/mozc-live-exp}/fcitx5_keytrace.log"
mkdir -p "$(dirname "$LOG")"
SECS=${1:-30}

PID=$(pgrep -x fcitx5 | head -1)
if [ -z "$PID" ]; then echo "fcitx5 is not running"; exit 1; fi
# Take the graphical session environment from the running fcitx5.
while IFS= read -r -d '' kv; do
  case "$kv" in
    DISPLAY=*|XAUTHORITY=*|DBUS_SESSION_BUS_ADDRESS=*|XDG_*=*|WAYLAND_DISPLAY=*) export "$kv" ;;
  esac
done < /proc/$PID/environ

echo "Restarting fcitx5 with key_trace logging for ${SECS}s ..."
fcitx5 -r --verbose='key_trace=5' > "$LOG" 2>&1 &
TRACE_PID=$!
sleep 2
cat <<'EOF'

In a text editor window, with Mozc (Japanese input) ON, please do:
  1. Tap Space quickly 3 times (with nothing typed)
  2. Hold Space for about 2 seconds, release   (do this twice)
  3. Type: a i u, then tap Space once (conversion), then hold Space for 2 seconds
  4. Hold Space, and while holding it type "a", then release Space
  5. Press Enter
EOF
sleep "$SECS"

echo "Restoring normal fcitx5 ..."
fcitx5 -r -d > /dev/null 2>&1
sleep 1
kill "$TRACE_PID" 2> /dev/null
echo "Log: $LOG ($(grep -c 'KeyEvent' "$LOG") key events)"
