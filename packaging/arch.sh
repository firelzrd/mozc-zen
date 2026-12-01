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

# Arch Linux packages (pacman -U) from a stage (packaging/stage.sh):
#   fcitx5-mozc-zen-<v>-1-x86_64.pkg.tar.zst,
#   mozc-zen-lm-<lv>-1-any.pkg.tar.zst (conversion models),
#   mozc-zen-voice-<vv>-1-any.pkg.tar.zst (voice models),
# and PKGBUILD, PKGBUILD-lm, PKGBUILD-voice installing them from the GitHub
# release.
#
#   packaging/arch.sh STAGE_DIR OUT_DIR    (as root: makepkg runs as "builder")
set -euo pipefail
ST=$(cd "${1:?usage: arch.sh STAGE_DIR OUT_DIR}" && pwd)
mkdir -p "${2:?}"
OUT=$(cd "$2" && pwd)
V=$(cat "$ST/VERSION")
LV=$(cat "$ST/LM_VERSION")
VV=$(cat "$ST/VOICE_VERSION")
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
MAIN="fcitx5-mozc-zen-$V-1-x86_64.pkg.tar.zst"
LM="mozc-zen-lm-$LV-1-any.pkg.tar.zst"
VOICE="mozc-zen-voice-$VV-1-any.pkg.tar.zst"
MAIN_FIELDS="pkgdesc=\"Mozc Zen: live, neural kana-kanji conversion and voice input for fcitx5\"
url=https://github.com/firelzrd/mozc-zen
license=(BSD-3-Clause LGPL-2.1-or-later MIT Apache-2.0)
depends=(fcitx5 libpulse qt6-base gcc-libs glibc)
optdepends=(\"mozc-zen-lm>=$LV: neural conversion (zenz), much more accurate\"
            \"mozc-zen-voice>=$VV: voice input\"
            \"vulkan-icd-loader: GPU acceleration of the conversion (Vulkan)\")
options=(!strip !debug)"
LM_FIELDS="pkgdesc=\"Mozc Zen: conversion models (zenz)\"
url=https://github.com/firelzrd/mozc-zen
license=(CC-BY-SA-4.0)
options=(!strip !debug)"
VOICE_FIELDS="pkgdesc=\"Mozc Zen: voice input models (ReazonSpeech, Silero VAD)\"
url=https://github.com/firelzrd/mozc-zen
license=(Apache-2.0 MIT)
options=(!strip !debug)"

# The main package's install script: the NPU's udev rule
# (70-mozc-zen-npu.rules) applies at once, and its access goes with it.
cat > "$T/fcitx5-mozc-zen.install" <<'SH'
_udev() {
  if command -v udevadm > /dev/null 2>&1; then
    udevadm control --reload-rules > /dev/null 2>&1 || true
    udevadm trigger --subsystem-match=accel --action=change > /dev/null 2>&1 || true
  fi
}
post_install() { _udev; }
post_upgrade() { _udev; }
post_remove() { _udev; }
SH

# pkgbuild DIR NAME VERSION ARCH FIELDS TREE: a PKGBUILD packaging a staged tree.
pkgbuild() {
  mkdir -p "$1"
  cat > "$1/PKGBUILD" <<PKG
# Packages a Mozc Zen stage made by packaging/stage.sh.
pkgname=$2
pkgver=$3
pkgrel=1
arch=($4)
$5

package() {
  cp -a "$6/." "\$pkgdir/"
  install -d "\$pkgdir/usr/share/licenses/\$pkgname"
  cp -a "\$pkgdir/usr/share/doc/\$pkgname/." "\$pkgdir/usr/share/licenses/\$pkgname/"
}
PKG
}
pkgbuild "$T/main" fcitx5-mozc-zen "$V" x86_64 "$MAIN_FIELDS
install=fcitx5-mozc-zen.install" "$ST/main"
cp "$T/fcitx5-mozc-zen.install" "$T/main/"
pkgbuild "$T/lm" mozc-zen-lm "$LV" any "$LM_FIELDS" "$ST/lm"
pkgbuild "$T/voice" mozc-zen-voice "$VV" any "$VOICE_FIELDS" "$ST/voice"
chmod -R a+rX "$ST" "$T"
for d in main lm voice; do
  if [ "$(id -u)" = 0 ]; then
    id builder > /dev/null 2>&1 || useradd -m builder
    chown -R builder "$T/$d"
    (cd "$T/$d" && runuser -u builder -- makepkg -f --nodeps > makepkg.log 2>&1) ||
      { cat "$T/$d/makepkg.log" >&2; exit 1; }
  else
    (cd "$T/$d" && makepkg -f --nodeps > makepkg.log 2>&1) ||
      { cat "$T/$d/makepkg.log" >&2; exit 1; }
  fi
  cp "$T/$d"/*.pkg.tar.zst "$OUT/"
done

# PKGBUILDs for users (e.g. the AUR): the packages of the GitHub release $V.
# userpkgbuild FILE NAME VERSION ARCH FIELDS PACKAGE_FILE
userpkgbuild() {
  cat > "$OUT/$1" <<PKG
# Mozc Zen, prebuilt: $6 of the GitHub release $V.
pkgname=$2-bin
pkgver=$3
pkgrel=1
arch=($4)
$5
provides=($2)
conflicts=($2)
source=("https://github.com/firelzrd/mozc-zen/releases/download/v$V/$6")
noextract=("$6")
sha256sums=('$(sha256sum "$OUT/$6" | cut -d' ' -f1)')

package() {
  bsdtar -xf "\$srcdir/$6" -C "\$pkgdir" --exclude '.*'
}
PKG
}
userpkgbuild PKGBUILD fcitx5-mozc-zen "$V" x86_64 "$MAIN_FIELDS
install=fcitx5-mozc-zen.install" "$MAIN"
cp "$T/fcitx5-mozc-zen.install" "$OUT/"
userpkgbuild PKGBUILD-lm mozc-zen-lm "$LV" any "$LM_FIELDS" "$LM"
userpkgbuild PKGBUILD-voice mozc-zen-voice "$VV" any "$VOICE_FIELDS" "$VOICE"
ls "$OUT"/*.pkg.tar.zst "$OUT"/PKGBUILD*
