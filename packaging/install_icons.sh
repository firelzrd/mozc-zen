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

# Install the icons of the fcitx5 addon into the hicolor theme under DATADIR
# (/usr/share for the packages, ~/.local/share for a local install): the
# input method icon (fcitx-mozc-zen), the composition mode icons of the
# panel and the menu (fcitx-mozc-zen-hiragana ...) and those of the tools.
# The names are Mozc Zen's own, so that they never replace or meet those of
# the distribution's fcitx5-mozc (fcitx-mozc-*). The images are Mozc's
# (src/data/images; the 48x48 tool icons from scripts/icons).
#
#   packaging/install_icons.sh DATADIR
#
# With --list, only print the installed paths (relative to DATADIR).
set -euo pipefail
TOP=$(cd "$(dirname "$0")/.." && pwd)
LIST=
if [ "${1:-}" = --list ]; then
  LIST=1
  shift
fi
DATADIR=${1:-}
if [ -z "$LIST" ] && [ -z "$DATADIR" ]; then
  echo "usage: install_icons.sh [--list] DATADIR" >&2
  exit 1
fi
IMG="$TOP/src/data/images"

# icon SIZE SUFFIX SOURCE: fcitx-mozc-zen<SUFFIX> in hicolor/SIZE/apps.
icon() {
  local path="icons/hicolor/$1/apps/fcitx-mozc-zen$2.${3##*.}"
  if [ -n "$LIST" ]; then
    echo "$path"
  else
    install -D -m 644 "$3" "$DATADIR/$path"
  fi
}

icon 32x32 "" "$IMG/unix/ime_product_icon_opensource-32.png"
icon 128x128 "" "$IMG/product_icon_32bpp-128.png"
icon scalable "" "$IMG/icon.svg"
# The composition modes: suffix, PNG name, SVG name.
while read -r name png svg; do
  icon 16x16 "-$name" "$IMG/unix/ui-$png.png"
  icon 48x48 "-$name" "$IMG/unix/48x48/$png.png"
  icon scalable "-$name" "$IMG/$svg.svg"
done <<'MODES'
direct direct direct
hiragana hiragana hiragana
katakana-full katakana_full full_katakana
katakana-half katakana_half half_katakana
alpha-full alpha_full full_ascii
alpha-half alpha_half half_ascii
MODES
# The tools.
for name in dictionary properties tool; do
  icon 16x16 "-$name" "$IMG/unix/ui-$name.png"
  icon 48x48 "-$name" "$TOP/scripts/icons/ui-$name.png"
done
