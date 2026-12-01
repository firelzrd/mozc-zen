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

# .rpm packages from a stage (packaging/stage.sh):
#   fcitx5-mozc-zen-<v>-1.<dist>.x86_64.rpm,
#   mozc-zen-lm-<lv>-1.noarch.rpm (conversion models, LM_VERSION),
#   mozc-zen-voice-<vv>-1.noarch.rpm (voice models, VOICE_VERSION)
#
#   packaging/rpm.sh STAGE_DIR OUT_DIR
set -euo pipefail
ST=$(cd "${1:?usage: rpm.sh STAGE_DIR OUT_DIR}" && pwd)
mkdir -p "${2:?}"
OUT=$(cd "$2" && pwd)
V=$(cat "$ST/VERSION")
LV=$(cat "$ST/LM_VERSION")
VV=$(cat "$ST/VOICE_VERSION")
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT

# files SUBTREE: the %files list of a staged tree (with its own directories).
files() {
  local d
  (cd "$ST/$1"
   find . -mindepth 1 \( -type f -o -type l \) | sed 's|^\.||'
   # The package's own directories (not the system's, e.g. /usr/share/doc).
   for d in usr/lib/mozc-zen usr/share/mozc-zen usr/share/doc/*; do
     [ -d "$d" ] || continue
     echo "%dir /$d"
     find "$d" -mindepth 1 -type d | sed 's|^|%dir /|'
   done) | sort -u
}
files main > "$T/main.files"
files lm > "$T/lm.files"
files voice > "$T/voice.files"

COMMON='%global debug_package %{nil}
%global __strip /bin/true
%global __brp_strip %{nil}
%global _build_id_links none'
cat > "$T/mozc-zen.spec" <<SPEC
$COMMON

# llama.cpp's libraries in /usr/lib/mozc-zen are private: not provided to
# other packages, and required only from this one. Its Vulkan backend (GPU
# acceleration, off by default) needs the Vulkan loader, only recommended.
%global __provides_exclude_from ^/usr/lib/mozc-zen/.*\$
%global __requires_exclude ^lib(llama|ggml|vulkan).*\$

Name: fcitx5-mozc-zen
Version: $V
Release: 1%{?dist}
Summary: Mozc Zen: live, neural kana-kanji conversion and voice input
License: BSD-3-Clause AND LGPL-2.1-or-later AND MIT AND Apache-2.0
URL: https://github.com/firelzrd/mozc-zen
Requires: fcitx5
Recommends: mozc-zen-lm >= $LV
Recommends: mozc-zen-voice >= $VV
Recommends: vulkan-loader

%description
Japanese input method for fcitx5 based on Mozc. While typing, the text is
shown converted and Enter commits it. Conversion uses the zenz model on
llama.cpp (CPU: AVX2; optionally the GPU through Vulkan). Holding Space
records speech, recognized on the CPU by ReazonSpeech (sherpa-onnx), which
is added to the input.

%install
cp -a $ST/main/. %{buildroot}/

%post
# The icons (/usr/share/icons/hicolor): Fedora refreshes the icon cache by
# its file triggers, other distributions may not.
if [ -x /usr/bin/gtk-update-icon-cache ]; then
  gtk-update-icon-cache -q -f /usr/share/icons/hicolor > /dev/null 2>&1 || :
fi
# The NPU's udev rule (70-mozc-zen-npu.rules) applies at once.
if command -v udevadm > /dev/null 2>&1; then
  udevadm control --reload-rules > /dev/null 2>&1 || true
  udevadm trigger --subsystem-match=accel --action=change > /dev/null 2>&1 || true
fi

%postun
if [ -x /usr/bin/gtk-update-icon-cache ]; then
  gtk-update-icon-cache -q -f /usr/share/icons/hicolor > /dev/null 2>&1 || :
fi
if command -v udevadm > /dev/null 2>&1; then
  udevadm control --reload-rules > /dev/null 2>&1 || true
  udevadm trigger --subsystem-match=accel --action=change > /dev/null 2>&1 || true
fi

%files -f $T/main.files
SPEC
# The model packages: their own versions, so their own specs.
cat > "$T/mozc-zen-lm.spec" <<SPEC
$COMMON

Name: mozc-zen-lm
Version: $LV
Release: 1
Summary: Mozc Zen: conversion models
License: CC-BY-SA-4.0
URL: https://github.com/firelzrd/mozc-zen
BuildArch: noarch

%description
The neural kana-kanji conversion models of Mozc Zen (zenz-v3.2 small and
xsmall).

%install
cp -a $ST/lm/. %{buildroot}/

%files -f $T/lm.files
SPEC
cat > "$T/mozc-zen-voice.spec" <<SPEC
$COMMON

Name: mozc-zen-voice
Version: $VV
Release: 1
Summary: Mozc Zen: voice input models
License: Apache-2.0 AND MIT
URL: https://github.com/firelzrd/mozc-zen
BuildArch: noarch

%description
The speech recognition model (ReazonSpeech k2 v2) and the voice activity
detector (Silero VAD) of Mozc Zen's voice input. Without them, voice input
is off.

%install
cp -a $ST/voice/. %{buildroot}/

%files -f $T/voice.files
SPEC
for spec in mozc-zen mozc-zen-lm mozc-zen-voice; do
  rpmbuild -bb --define "_topdir $T/rpmbuild" --define "_rpmdir $OUT" \
    --define "_build_name_fmt %%{NAME}-%%{VERSION}-%%{RELEASE}.%%{ARCH}.rpm" \
    "$T/$spec.spec" > "$T/rpmbuild.log" 2>&1 || { cat "$T/rpmbuild.log" >&2; exit 1; }
done
ls "$OUT"/*.rpm
