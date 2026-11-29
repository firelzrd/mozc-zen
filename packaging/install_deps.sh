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

# Install what packaging/build.sh needs, in a fresh container of a supported
# distribution (as root). Prints the variables to set (CC, CXX and maybe
# MOZC_ZEN_BAZEL_FLAGS, comma-separated extra Bazel flags, and
# MOZC_ZEN_QT_PKGCONFIG, a directory of Qt pkg-config files in the source
# tree) on its last line.
#
#   packaging/install_deps.sh ubuntu22.04|ubuntu24.04|debian12|fedora|arch
set -euo pipefail
case "${1:?usage: install_deps.sh DISTRO}" in
  ubuntu22.04|ubuntu24.04|debian12)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    PKGS="build-essential git curl ca-certificates python3 pkg-config cmake
          patch unzip bzip2 file binutils dpkg-dev gettext libfcitx5core-dev
          libfcitx5config-dev libfcitx5utils-dev fcitx5-modules-dev libpulse-dev
          qt6-base-dev qt6-base-dev-tools libgl-dev"
    # Ubuntu 22.04's GCC 11 is too old for Mozc: GCC 12.
    [ "$1" = ubuntu22.04 ] && PKGS="$PKGS gcc-12 g++-12"
    apt-get install -y -qq --no-install-recommends $PKGS > /dev/null
    # Ubuntu 22.04's Qt 6 has no pkg-config files: Mozc's own (docker/).
    if [ "$1" = ubuntu22.04 ]; then
      echo "CC=gcc-12 CXX=g++-12 MOZC_ZEN_QT_PKGCONFIG=docker/ubuntu22.04/qt6-core-pkgconfig"
    else
      echo "CC=gcc CXX=g++"
    fi
    ;;
  fedora)
    dnf install -y -q gcc-c++ git curl python3 pkgconf-pkg-config cmake patch \
      unzip bzip2 file binutils findutils diffutils which rpm-build gettext \
      fcitx5-devel pulseaudio-libs-devel lld qt6-qtbase-devel > /dev/null
    # GNU ld 2.47 crashes (SIGSEGV) linking one of Mozc's build tools: lld.
    echo "CC=gcc CXX=g++ MOZC_ZEN_BAZEL_FLAGS=--linkopt=-fuse-ld=lld,--host_linkopt=-fuse-ld=lld"
    ;;
  arch)
    pacman -Syu --noconfirm --needed base-devel git curl python cmake unzip gettext \
      fcitx5 libpulse qt6-base > /dev/null
    echo "CC=gcc CXX=g++"
    ;;
  *) echo "unknown distribution: $1" >&2; exit 1 ;;
esac
