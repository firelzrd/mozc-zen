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

# Build Mozc Zen with this system's compiler and fcitx5, and lay out the
# files of its two packages:
#   STAGE/main   fcitx5-mozc-zen: the addon, the sherpa-onnx library, the
#                tools, words, docs and licenses
#   STAGE/lm     mozc-zen-lm (architecture independent): the zenz
#                conversion models
#   STAGE/voice  mozc-zen-voice (architecture independent): the speech
#                recognition model and the voice activity detector
#
#   packaging/stage.sh CACHE_DIR STAGE_DIR    (after packaging/fetch.sh)
#
# CC / CXX choose the compiler (default gcc / g++), MOZC_ZEN_BAZEL_FLAGS adds
# Bazel flags (comma-separated). llama.cpp's CPU backend is built for AVX2
# (with FMA/F16C/BMI2; no -march=native); the rest needs only x86-64.
set -euo pipefail
TOP=$(cd "$(dirname "$0")/.." && pwd)
C=$(cd "${1:?usage: stage.sh CACHE_DIR STAGE_DIR}" && pwd)
mkdir -p "${2:?usage: stage.sh CACHE_DIR STAGE_DIR}"
ST=$(cd "$2" && pwd)
CC=${CC:-gcc}
CXX=${CXX:-g++}
CC=$(command -v "$CC")
CXX=$(command -v "$CXX")
VERSION=$(cat "$TOP/packaging/VERSION")
L="$C/src/llama.cpp"
S="$C/src/sherpa-onnx-2.0.3"
# Per distribution and compiler (one cache can serve several containers).
B="$C/build-$(. /etc/os-release && echo "$ID$VERSION_ID")-$(basename "$CXX")"

# 1. llama.cpp as shared libraries whose backends are loaded at run time
# (from /usr/lib/mozc-zen, next to libllama): ggml builds a CPU backend for
# each x86-64 level; one is shipped, AVX2 ("haswell"), which zenz loads on
# every CPU that has it (src/zenz/cpu_variant.h). The Vulkan backend (GPU
# acceleration, off by default) is loaded only when that is on; it needs
# libvulkan.so.1, which the package recommends. Every library finds the
# others in its own directory ($ORIGIN).
LP="$B/llama-dl-prefix"
VK="$C/src/vulkan-sdk-1.4.363.1"
LLAMA_LIBS="libllama.so libggml.so libggml-base.so"
LLAMA_BACKENDS="libggml-cpu-haswell.so libggml-vulkan.so"
if [ ! -f "$LP/lib/libggml-vulkan.so" ] ||
   ! cmp -s "$L/.mozc-zen.patch" "$LP/.mozc-zen.patch"; then
  rm -rf "$B/llama-dl"
  VULKAN_SDK="$VK" CC="$CC" CXX="$CXX" cmake -S "$L" -B "$B/llama-dl" \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON -DGGML_BACKEND_DL=ON \
    -DGGML_CPU_ALL_VARIANTS=ON -DGGML_NATIVE=OFF -DGGML_OPENMP=OFF \
    -DGGML_VULKAN=ON -DVulkan_INCLUDE_DIR="$VK/include" \
    -DVulkan_LIBRARY="$VK/lib/VulkanLoader/lib/libvulkan.so" \
    -DVulkan_GLSLC_EXECUTABLE="$VK/bin/glslc" \
    -DSPIRV-Headers_DIR="$VK/share/cmake/SPIRV-Headers" \
    -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON -DCMAKE_INSTALL_RPATH='$ORIGIN' \
    -DLLAMA_CURL=OFF -DLLAMA_BUILD_TESTS=OFF -DLLAMA_BUILD_TOOLS=OFF \
    -DLLAMA_BUILD_EXAMPLES=OFF -DLLAMA_BUILD_SERVER=OFF \
    -DLLAMA_BUILD_COMMON=OFF > /dev/null
  VULKAN_SDK="$VK" cmake --build "$B/llama-dl" -j"$(nproc)" --target llama > /dev/null
  rm -rf "$LP" && mkdir -p "$LP/include" "$LP/lib"
  cp "$L/include/llama.h" "$L/ggml/include/"*.h "$LP/include/"
  for f in $LLAMA_LIBS; do cp -a "$B/llama-dl/bin/$f"* "$LP/lib/"; done
  for f in $LLAMA_BACKENDS; do cp "$B/llama-dl/bin/$f" "$LP/lib/"; done
  cp "$L/.mozc-zen.patch" "$LP/.mozc-zen.patch"  # built with this patch
fi

# 2. sherpa-onnx as one library exporting only its C API (ONNX Runtime
# bundles its own abseil and protobuf, which must not meet Mozc's).
SO_SHERPA="$B/libsherpa-onnx-mozczen.so"
if [ ! -f "$SO_SHERPA" ]; then
  printf '{\n  global: SherpaOnnx*;\n  local: *;\n};\n' > "$B/sherpa-exports.map"
  mapfile -t ARCHIVES < <(ls "$S/lib"/*.a | grep -vE 'c-api|cxx-api|portaudio')
  "$CC" -shared -fPIC -o "$SO_SHERPA" \
    -Wl,--version-script="$B/sherpa-exports.map" -Wl,--no-undefined \
    -Wl,-Bsymbolic -Wl,--gc-sections \
    -Wl,--whole-archive "$S/lib/libsherpa-onnx-c-api.a" -Wl,--no-whole-archive \
    -Wl,--start-group "${ARCHIVES[@]}" -Wl,--end-group \
    -lstdc++ -lpthread -ldl -lm
  strip --strip-unneeded "$SO_SHERPA"
  if nm -D --defined-only "$SO_SHERPA" | grep -qv ' SherpaOnnx'; then
    echo "error: unexpected exported symbols in $SO_SHERPA" >&2
    exit 1
  fi
fi

# 3. The addon and mozc_tool (settings, dictionary tool; Qt 6).
if [ -n "${MOZC_ZEN_QT_PKGCONFIG:-}" ]; then
  export PKG_CONFIG_PATH="$TOP/$MOZC_ZEN_QT_PKGCONFIG${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
fi
cd "$TOP/src"
IFS=, read -r -a EXTRA <<< "${MOZC_ZEN_BAZEL_FLAGS:-}"
"$C/bin/bazelisk" build -c opt --copt=-fPIC --config oss_linux \
  --repo_env=CC="$CC" --repo_env=CXX="$CXX" "${EXTRA[@]}" \
  --repo_env=MOZC_LLAMA_PREFIX="$LP" --repo_env=MOZC_SHERPA_PREFIX="$S" \
  --//unix/fcitx5:use_server=False //unix/fcitx5:fcitx5-mozc.so \
  //gui/tool:mozc_tool
SO="$TOP/src/bazel-bin/unix/fcitx5/fcitx5-mozc.so"
TOOL="$TOP/src/bazel-bin/gui/tool/mozc_tool"
# No AVX-512 in what is shipped.
for f in "$SO" $LLAMA_LIBS $LLAMA_BACKENDS; do
  [ "$f" = "$SO" ] || f="$LP/lib/$f"
  if objdump -d "$f" | grep -q -m1 -E '%zmm[0-9]'; then
    echo "error: AVX-512 instructions in $f" >&2
    exit 1
  fi
done

# 4. Stage.
rm -rf "$ST/main" "$ST/data" "$ST/lm" "$ST/voice"
M="$ST/main"
LMD="$ST/lm"
VD="$ST/voice"
FCITX_LIBDIR="$(pkg-config --variable=libdir Fcitx5Core)/fcitx5"
install -D -m 644 "$SO" "$M$FCITX_LIBDIR/fcitx5-mozczen.so"
strip --strip-unneeded "$M$FCITX_LIBDIR/fcitx5-mozczen.so"
install -d "$M/usr/share/fcitx5/addon" "$M/usr/share/fcitx5/inputmethod"
cat > "$M/usr/share/fcitx5/addon/mozczen.conf" <<CONF
[Addon]
Name=Mozc Zen
Category=InputMethod
Library=fcitx5-mozczen
Type=SharedLibrary
OnDemand=True
Configurable=True

[Addon/OptionalDependencies]
0=clipboard
CONF
cat > "$M/usr/share/fcitx5/inputmethod/mozczen.conf" <<CONF
[InputMethod]
Name=Mozc Zen
Icon=fcitx-mozc-zen
Label=あ
LangCode=ja
Addon=mozczen
Configurable=True
CONF
# The icons of the input method, the composition modes and the tools.
"$TOP/packaging/install_icons.sh" "$M/usr/share"
# Translations of the settings page (domain fcitx5-mozc-zen).
for po in "$TOP/src/unix/fcitx5/po/"*.po; do
  lang=$(basename "$po" .po)
  install -d "$M/usr/share/locale/$lang/LC_MESSAGES"
  msgfmt -o "$M/usr/share/locale/$lang/LC_MESSAGES/fcitx5-mozc-zen.mo" "$po"
done
# The settings and dictionary tools, opening Mozc Zen's profile (the addon
# starts them with $MOZC_USER_PROFILE_DIRECTORY).
install -D -m 755 "$TOOL" "$M/usr/lib/mozc-zen/mozc_tool"
strip --strip-unneeded "$M/usr/lib/mozc-zen/mozc_tool"
# Voice input: sherpa-onnx, loaded by the addon at run time.
install -D -m 644 "$SO_SHERPA" "$M/usr/lib/mozc-zen/libsherpa-onnx-mozczen.so"
# llama.cpp (the addon's RUNPATH) and its backends, by their sonames.
for f in $LLAMA_LIBS; do
  soname=$(objdump -p "$LP/lib/$f" | sed -n 's/^ *SONAME *//p')
  install -m 644 "$LP/lib/$soname" "$M/usr/lib/mozc-zen/$soname"
  strip --strip-unneeded "$M/usr/lib/mozc-zen/$soname"
done
for f in $LLAMA_BACKENDS; do
  install -m 644 "$LP/lib/$f" "$M/usr/lib/mozc-zen/$f"
  strip --strip-unneeded "$M/usr/lib/mozc-zen/$f"
done

# NPU acceleration (AMD XDNA, experimental): the prebuilt engines, per NPU
# generation and model shape, and XRT's user-space libraries (its driver
# shim without MAP_LOCKED), src/zenz/npu/prebuilt; the engines find XRT in
# npu/xrt/lib (their run path). And the udev rule giving the active
# session's user the NPU (applied by the package scripts).
NPU="$TOP/src/zenz/npu/prebuilt"
(cd "$NPU" && find xdna* xrt/lib -type f ! -name '*.patch') | while read -r f; do
  install -D -m 644 "$NPU/$f" "$M/usr/lib/mozc-zen/npu/$f"
done
install -D -m 644 "$TOP/packaging/70-mozc-zen-npu.rules" \
  "$M/usr/lib/udev/rules.d/70-mozc-zen-npu.rules"

DOC="$M/usr/share/doc/fcitx5-mozc-zen"
LIC="$DOC/licenses"
install -d "$LIC"
install -m 644 "$TOP/LICENSE" "$LIC/mozc-LICENSE"
install -m 644 "$TOP/src/data/dictionary_oss/README.txt" \
  "$LIC/mozc-dictionary_oss-README.txt"
install -m 644 "$L/LICENSE" "$LIC/llama.cpp-LICENSE"
install -m 644 "$TOP/packaging/licenses/xrt-LICENSE" "$LIC/"
install -m 644 "$TOP/src/zenz/npu/prebuilt/MANIFEST" "$DOC/npu-MANIFEST"
install -m 644 "$TOP/packaging/licenses/sherpa-onnx-LICENSE" \
  "$TOP/packaging/licenses/onnxruntime-LICENSE" \
  "$TOP/packaging/licenses/onnxruntime-ThirdPartyNotices.txt" "$LIC/"
install -m 644 "$TOP/packaging/copyright" "$DOC/copyright"
install -m 644 "$TOP/packaging/README" "$DOC/README"

# The conversion models.
install -D -m 644 "$C/models/zenz-small.gguf" "$LMD/usr/share/mozc-zen/zenz-small.gguf"
install -D -m 644 "$C/models/zenz-xsmall.gguf" "$LMD/usr/share/mozc-zen/zenz-xsmall.gguf"
install -D -m 644 "$TOP/packaging/copyright-lm" \
  "$LMD/usr/share/doc/mozc-zen-lm/copyright"
# The voice models.
for f in encoder-epoch-99-avg-1.int8.onnx decoder-epoch-99-avg-1.int8.onnx \
         joiner-epoch-99-avg-1.int8.onnx tokens.txt; do
  install -D -m 644 "$C/models/reazon-k2/$f" "$VD/usr/share/mozc-zen/reazon-k2/$f"
done
install -D -m 644 "$C/models/silero_vad.onnx" "$VD/usr/share/mozc-zen/silero_vad.onnx"
VDOC="$VD/usr/share/doc/mozc-zen-voice"
install -D -m 644 "$TOP/packaging/copyright-voice" "$VDOC/copyright"
install -D -m 644 "$TOP/packaging/licenses/silero-vad-LICENSE" \
  "$VDOC/licenses/silero-vad-LICENSE"
echo "$VERSION" > "$ST/VERSION"
# The model packages have their own versions, raised only when they change,
# so that a release does not make everyone download them again.
cat "$TOP/packaging/LM_VERSION" > "$ST/LM_VERSION"
cat "$TOP/packaging/VOICE_VERSION" > "$ST/VOICE_VERSION"
echo "staged $VERSION in $ST"
