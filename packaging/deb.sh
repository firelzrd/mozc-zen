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

# .deb packages from a stage (packaging/stage.sh):
#   fcitx5-mozc-zen_<v>-1+<distro>_amd64.deb   (built for that distribution)
#   mozc-zen-lm_<lv>_all.deb            (conversion models; for any)
#   mozc-zen-voice_<vv>_all.deb         (voice models; for any)
# The model packages have their own versions (packaging/LM_VERSION,
# VOICE_VERSION).
#
#   packaging/deb.sh STAGE_DIR OUT_DIR [DISTRO, default from /etc/os-release]
set -euo pipefail
ST=$(cd "${1:?usage: deb.sh STAGE_DIR OUT_DIR [DISTRO]}" && pwd)
mkdir -p "${2:?}"
OUT=$(cd "$2" && pwd)
DISTRO=${3:-$(. /etc/os-release && echo "$ID$VERSION_ID")}
V=$(cat "$ST/VERSION")
LV=$(cat "$ST/LM_VERSION")
VV=$(cat "$ST/VOICE_VERSION")
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT

# Library dependencies of the binaries, as dpkg-shlibdeps finds them.
cp -a "$ST/main" "$T/main"
mkdir -p "$T/shlibs/debian"
printf 'Source: mozc-zen\n\nPackage: fcitx5-mozc-zen\nArchitecture: amd64\n' \
  > "$T/shlibs/debian/control"
# llama.cpp's libraries are the package's own (in /usr/lib/mozc-zen); its
# Vulkan backend (GPU acceleration, off by default, loaded only then) needs
# libvulkan1, which is only recommended.
mapfile -t ELFS < <(find "$T/main" -type f \( -name '*.so' -o -name '*.so.*' -o -perm -u+x \) \
                      ! -name libggml-vulkan.so)
SHLIBS=$(cd "$T/shlibs" && dpkg-shlibdeps -O --ignore-missing-info \
           -l"$T/main/usr/lib/mozc-zen" -l"$T/main/usr/lib/mozc-zen/npu/xrt/lib" \
           "${ELFS[@]/#/-e}" 2> /dev/null |
         sed -n 's/^shlibs:Depends=//p')

control() {  # control ROOT FIELDS...
  local root=$1
  shift
  install -d "$root/DEBIAN"
  {
    printf '%s\n' "$@"
    echo "Installed-Size: $(du -sk --exclude=DEBIAN "$root" | cut -f1)"
    echo "Maintainer: Masahito Suzuki"
    echo "Section: utils"
    echo "Priority: optional"
  } > "$root/DEBIAN/control"
  (cd "$root" && find usr -type f -exec md5sum {} + > DEBIAN/md5sums)
}

control "$T/main" \
  "Package: fcitx5-mozc-zen" "Version: $V-1+$DISTRO" "Architecture: amd64" \
  "Depends: fcitx5, qt6-qpa-plugins, $SHLIBS" \
  "Recommends: mozc-zen-lm (>= $LV), mozc-zen-voice (>= $VV), libvulkan1" \
  "Suggests: fcitx5-mozc, mesa-vulkan-drivers" \
  "Description: Mozc Zen: live, neural kana-kanji conversion and voice input
 Japanese input method for fcitx5 based on Mozc. While typing, the text is
 shown converted (spans the model is unsure about stay in kana) and Enter
 commits it. Conversion uses the zenz model on llama.cpp (CPU: AVX2;
 optionally the GPU through Vulkan).
 Holding Space records speech, recognized on the CPU by ReazonSpeech
 (sherpa-onnx), which is added to the input.
 Installs as \"Mozc Zen\" next to the distribution's Mozc."
# The NPU's udev rule (70-mozc-zen-npu.rules) applies at once, and its
# access goes with the package.
for script in postinst postrm; do
  cat > "$T/main/DEBIAN/$script" <<'SH'
#!/bin/sh
set -e
if command -v udevadm > /dev/null 2>&1; then
  udevadm control --reload-rules > /dev/null 2>&1 || true
  udevadm trigger --subsystem-match=accel --action=change > /dev/null 2>&1 || true
fi
exit 0
SH
  chmod 755 "$T/main/DEBIAN/$script"
done
dpkg-deb -Zxz --root-owner-group --build "$T/main" \
  "$OUT/fcitx5-mozc-zen_${V}-1+${DISTRO}_amd64.deb" > /dev/null

cp -a "$ST/lm" "$T/lm"
control "$T/lm" \
  "Package: mozc-zen-lm" "Version: $LV" "Architecture: all" \
  "Description: Mozc Zen: conversion models
 The neural kana-kanji conversion models of Mozc Zen (zenz-v3.2 small and
 xsmall)."
dpkg-deb -Zxz --root-owner-group --build "$T/lm" \
  "$OUT/mozc-zen-lm_${LV}_all.deb" > /dev/null

cp -a "$ST/voice" "$T/voice"
control "$T/voice" \
  "Package: mozc-zen-voice" "Version: $VV" "Architecture: all" \
  "Description: Mozc Zen: voice input models
 The speech recognition model (ReazonSpeech k2 v2) and the voice activity
 detector (Silero VAD) of Mozc Zen's voice input. Without them, voice input
 is off."
dpkg-deb -Zxz --root-owner-group --build "$T/voice" \
  "$OUT/mozc-zen-voice_${VV}_all.deb" > /dev/null
ls "$OUT"/*.deb
