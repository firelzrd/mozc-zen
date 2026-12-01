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

# Rebuilds xdna-driver's driver shim (libxrt_driver_xdna) with buffer.cpp
# compiled again (the file the patch changes) and the shim's other objects
# as they are, from the build's compile command and link line (no CMake);
# (norunpath.py then removes the build tree's run path).
import json, subprocess, sys
out = sys.argv[1]
B = "/src/build/Release"
cc = [e for e in json.load(open(f"{B}/compile_commands.json"))
      if e["directory"] == f"{B}/src/shim" and e["file"].endswith("/src/shim/buffer.cpp")]
assert len(cc) == 1
subprocess.run(cc[0]["command"], shell=True, cwd=cc[0]["directory"], check=True)
link = open(f"{B}/src/shim/CMakeFiles/xrt_driver_xdna.dir/link.txt").read().strip()
subprocess.run(link, shell=True, cwd=f"{B}/src/shim", check=True)
subprocess.run(["cp", f"{B}/src/shim/libxrt_driver_xdna.so.2.28.0", out], check=True)
