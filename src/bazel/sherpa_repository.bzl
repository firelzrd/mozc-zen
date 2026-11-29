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

"""Repository rule for the sherpa-onnx C API header (used by voice input).

Set MOZC_SHERPA_PREFIX (e.g. with --repo_env=MOZC_SHERPA_PREFIX=/path) to a
directory with include/sherpa-onnx/c-api/c-api.h (see
experiments/asr/setup_sherpa.sh). The library itself,
libsherpa-onnx-mozczen.so, is loaded at run time (voice/voice_input.cc), so
ONNX Runtime's own abseil and protobuf stay apart from Mozc's (on Windows
sherpa-onnx-c-api.dll). The microphone is //voice:microphone. Without the
prefix,
@sherpa_onnx//:sherpa_onnx is empty and MOZC_HAVE_SHERPA is not defined, so
Mozc builds without voice input.
"""

_BUILD = """
load("@rules_cc//cc:cc_library.bzl", "cc_library")

package(default_visibility = ["//visibility:public"])

cc_library(
    name = "sherpa_onnx",
    hdrs = ["include/sherpa-onnx/c-api/c-api.h"],
    includes = ["include"],
    defines = ["MOZC_HAVE_SHERPA"],
    linkopts = select({
        "@platforms//os:windows": [],
        "//conditions:default": ["-ldl"],
    }),
)
"""

_BUILD_EMPTY = """
load("@rules_cc//cc:cc_library.bzl", "cc_library")

package(default_visibility = ["//visibility:public"])

cc_library(name = "sherpa_onnx")
"""

def _sherpa_repository_impl(repo_ctx):
    prefix = repo_ctx.getenv("MOZC_SHERPA_PREFIX")
    if not prefix:
        repo_ctx.file("BUILD.bazel", _BUILD_EMPTY)
        return
    repo_ctx.symlink(prefix + "/include", "include")
    repo_ctx.file("BUILD.bazel", _BUILD)

sherpa_repository = repository_rule(
    implementation = _sherpa_repository_impl,
    environ = ["MOZC_SHERPA_PREFIX"],
    local = True,
)
