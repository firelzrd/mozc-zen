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

"""Repository rule for a prebuilt llama.cpp (used by the zenz converter).

Set MOZC_LLAMA_PREFIX (e.g. with --repo_env=MOZC_LLAMA_PREFIX=/path) to a
directory with include/llama.h, include/ggml*.h and either

 * llama.cpp built with -DBUILD_SHARED_LIBS=ON -DGGML_BACKEND_DL=ON
   -DGGML_CPU_ALL_VARIANTS=ON (packaging/stage.sh): lib/libllama.so,
   lib/libggml.so, lib/libggml-base.so (and their versioned files), the
   backends (libggml-cpu-*.so) loaded at run time from the directory of
   libllama.so (zenz/cpu_variant.h); found at run time in /usr/lib/mozc-zen
   (the packages' directory, as RUNPATH) or $LD_LIBRARY_PATH. On Windows
   lib/llama.lib, lib/ggml.lib, lib/ggml-base.lib (import libraries) and
   bin/llama.dll, bin/ggml.dll, bin/ggml-base.dll and the backends
   (bin/ggml-cpu-*.dll), installed next to the server (.github/workflows/
   windows.yml); or

 * a static llama.cpp (experiments/zenz/setup.sh): lib/libllama.a,
   lib/libggml.a, lib/libggml-cpu.a, lib/libggml-base.a, built with
   -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
   -DGGML_OPENMP=OFF; on Windows lib/llama.lib, lib/ggml.lib,
   lib/ggml-cpu.lib, lib/ggml-base.lib, built by MSVC with the dynamic CRT
   (/MD, CMake's default), as the server links it.

Without it, @llama//:llama is empty and MOZC_HAVE_LLAMA is not defined, so
Mozc builds without zenz.
"""

_BUILD = """
load("@rules_cc//cc:cc_library.bzl", "cc_library")

package(default_visibility = ["//visibility:public"])

cc_library(
    name = "llama",
    hdrs = glob(["include/*.h"]),
    includes = ["include"],
    # Order matters for static linking.
    srcs = [
        "lib/libllama.a",
        "lib/libggml.a",
        "lib/libggml-cpu.a",
        "lib/libggml-base.a",
    ],
    defines = ["MOZC_HAVE_LLAMA"],
    linkopts = ["-lpthread", "-lm", "-ldl"],
    linkstatic = True,
)
"""

_BUILD_WINDOWS = """
load("@rules_cc//cc:cc_library.bzl", "cc_library")

package(default_visibility = ["//visibility:public"])

cc_library(
    name = "llama",
    hdrs = glob(["include/*.h"]),
    includes = ["include"],
    srcs = [
        "lib/llama.lib",
        "lib/ggml.lib",
        "lib/ggml-cpu.lib",
        "lib/ggml-base.lib",
    ],
    defines = ["MOZC_HAVE_LLAMA"],
    linkstatic = True,
)
"""

# Shared libraries with run-time loaded backends.
_BUILD_DL = """
load("@rules_cc//cc:cc_library.bzl", "cc_library")

package(default_visibility = ["//visibility:public"])

cc_library(
    name = "llama",
    hdrs = glob(["include/*.h"]),
    includes = ["include"],
    srcs = [
        "lib/libllama.so",
        "lib/libggml.so",
        "lib/libggml-base.so",
    ],
    defines = [
        "MOZC_HAVE_LLAMA",
        "MOZC_LLAMA_BACKEND_DL",
        "LLAMA_SHARED",
        "GGML_SHARED",
        "GGML_BACKEND_SHARED",
    ],
    linkopts = ["-ldl", "-Wl,-rpath,/usr/lib/mozc-zen"],
)
"""

_BUILD_DL_WINDOWS = """
load("@rules_cc//cc:cc_import.bzl", "cc_import")
load("@rules_cc//cc:cc_library.bzl", "cc_library")

package(default_visibility = ["//visibility:public"])

# The DLLs are installed next to the server (not by Bazel).
[cc_import(
    name = name + "_import",
    interface_library = "lib/" + name + ".lib",
    system_provided = True,
) for name in ["llama", "ggml", "ggml-base"]]

cc_library(
    name = "llama",
    hdrs = glob(["include/*.h"]),
    includes = ["include"],
    defines = [
        "MOZC_HAVE_LLAMA",
        "MOZC_LLAMA_BACKEND_DL",
        "LLAMA_SHARED",
        "GGML_SHARED",
        "GGML_BACKEND_SHARED",
    ],
    deps = [":llama_import", ":ggml_import", ":ggml-base_import"],
)
"""

_BUILD_EMPTY = """
load("@rules_cc//cc:cc_library.bzl", "cc_library")

package(default_visibility = ["//visibility:public"])

cc_library(name = "llama")
"""

def _llama_repository_impl(repo_ctx):
    prefix = repo_ctx.getenv("MOZC_LLAMA_PREFIX")
    if not prefix:
        repo_ctx.file("BUILD.bazel", _BUILD_EMPTY)
        return
    repo_ctx.symlink(prefix + "/include", "include")
    repo_ctx.symlink(prefix + "/lib", "lib")
    windows = repo_ctx.os.name.lower().startswith("windows")
    if windows:
        dl = repo_ctx.path(prefix + "/bin/llama.dll").exists
        build = _BUILD_DL_WINDOWS if dl else _BUILD_WINDOWS
    else:
        dl = repo_ctx.path(prefix + "/lib/libllama.so").exists
        build = _BUILD_DL if dl else _BUILD
    repo_ctx.file("BUILD.bazel", build)

llama_repository = repository_rule(
    implementation = _llama_repository_impl,
    environ = ["MOZC_LLAMA_PREFIX"],
    local = True,
)
