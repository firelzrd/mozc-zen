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


"""Repository rule for the files the Windows installer adds for Mozc Zen.

Set MOZC_ZEN_FILES_DIR (e.g. with --repo_env=MOZC_ZEN_FILES_DIR=/path) to a
directory laid out as the installation directory: the sherpa-onnx DLLs,
mozc-zen/ (the models and words.tsv) and licenses/ (see
.github/workflows/windows.yml). @mozc_zen_files//:files then has them all,
after the marker file ZEN_FILES at the top of the repository; without the
directory it has the marker only, and the installer adds nothing.

@mozc_zen_files//:ZEN_VERSION is Mozc Zen's version (packaging/VERSION), the
version of the installer.
"""

_BUILD = """
package(default_visibility = ["//visibility:public"])

filegroup(
    name = "files",
    srcs = ["ZEN_FILES"] + glob(["files/**"], allow_empty = True),
)

exports_files(["ZEN_VERSION"])
"""

def _zen_files_repository_impl(repo_ctx):
    repo_ctx.file("ZEN_FILES", "")
    version = repo_ctx.path(Label("//:MODULE.bazel")).dirname.dirname.get_child(
        "packaging",
        "VERSION",
    )
    repo_ctx.watch(version)
    repo_ctx.file("ZEN_VERSION", repo_ctx.read(version).strip() + "\n")
    directory = repo_ctx.getenv("MOZC_ZEN_FILES_DIR")
    if directory:
        repo_ctx.symlink(directory, "files")
    repo_ctx.file("BUILD.bazel", _BUILD)

zen_files_repository = repository_rule(
    implementation = _zen_files_repository_impl,
    environ = ["MOZC_ZEN_FILES_DIR"],
    local = True,
)
