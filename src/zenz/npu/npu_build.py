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

# Build helpers for the NPU designs: AIE kernel objects (Peano) and aiecc.
import os
import subprocess

from aie.utils.compile.utils import compile_mlir_module, cxx_core_compile_command


MLIR_AIE_SRC = os.environ.get("MLIR_AIE_SRC", os.path.expanduser(
    "~/.cache/mozc-zen-build/mlir-aie-src/mlir-aie"))  # for exp_f32.h
# The NPU generation the designs are built for: "npu" (XDNA1, Phoenix /
# Hawk Point, AIE2) or "npu2" (XDNA2, Strix / Strix Halo / Krackan, AIE2P).
DEVICE = os.environ.get("NPU_DEV", "npu")
ARCH = {"npu": "aie2", "npu2": "aie2p"}[DEVICE]


def compile_kernel(src, out, defines=(), arch=None, opt="-Oz"):
    """Compiles one AIE C++ kernel source to an object file."""
    arch = arch or ARCH
    cmd = cxx_core_compile_command(os.path.abspath(src), arch, os.path.abspath(out),
                                   include_dirs=[f"{MLIR_AIE_SRC}/aie_kernels/common",
                                                 os.path.dirname(os.path.abspath(src))],
                                   compile_args=[f"-D{d}" for d in defines] + [opt])
    subprocess.run(cmd, check=True)


def link_objects(objs, out):
    """Combines AIE objects into one relocatable object (ld.lld -r)."""
    lld = os.path.join(os.path.dirname(cxx_core_compile_command("x.cc", ARCH, "x.o")[0]), "ld.lld")
    subprocess.run([lld, "-r", "-o", os.path.abspath(out)] + [os.path.abspath(o) for o in objs], check=True)


def compile_design(module, od, cpp=True, options=None):
    od = os.path.abspath(od)
    """aiecc: xclbin, static instructions and the C++ instruction builder."""
    os.makedirs(f"{od}/work", exist_ok=True)
    compile_mlir_module(module, insts_path=None if cpp else f"{od}/insts.bin", xclbin_path=f"{od}/final.xclbin",
                        npu_cpp_path=f"{od}/txn.cpp" if cpp else None, work_dir=f"{od}/work",
                        options=options)
