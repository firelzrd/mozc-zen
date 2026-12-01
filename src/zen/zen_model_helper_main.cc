// Copyright 2026, Masahito Suzuki.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of the copyright holder nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.


// The model helper: the only part of the model download that runs with
// administrator rights (the settings tool starts it through pkexec on Linux,
// through UAC on Windows; the Windows installer runs "purge" when Mozc Zen
// is uninstalled). It works only on the download directory
// (ZenSystemDownloadDir) and only on the files it knows:
//
//   mozc_zen_model_helper install SOURCE   installs SOURCE as
//                                          zenz-medium.gguf after checking
//                                          its SHA-256
//   mozc_zen_model_helper remove           removes zenz-medium.gguf
//   mozc_zen_model_helper purge            removes the directory
//
// The exit code is a ModelHelperResult. Without administrator rights (tests)
// the directory is ZenDownloadDir(), which $MOZC_ZEN_DOWNLOAD_DIR can set.

#include <cstdio>
#include <string>
#include <vector>

#include "zen/zen_model_install.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>

#pragma comment(lib, "shell32.lib")
#endif  // _WIN32

namespace {

// The arguments as UTF-8 (on Windows, from the wide command line).
std::vector<std::string> Arguments(int argc, char** argv) {
  std::vector<std::string> args;
#ifdef _WIN32
  int count = 0;
  wchar_t** wide = ::CommandLineToArgvW(::GetCommandLineW(), &count);
  for (int i = 0; wide && i < count; ++i) {
    const int size = ::WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, nullptr,
                                           0, nullptr, nullptr);
    std::string arg(size > 0 ? size - 1 : 0, '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, arg.data(), size, nullptr,
                          nullptr);
    args.push_back(arg);
  }
  ::LocalFree(wide);
#else   // _WIN32
  args.assign(argv, argv + argc);
#endif  // _WIN32
  return args;
}

}  // namespace

int main(int argc, char** argv) {
  using namespace mozc::zen;
  const std::vector<std::string> args = Arguments(argc, argv);
  const std::string command = args.size() >= 2 ? args[1] : "";
  const std::string dir = ModelHelperDir();
  std::string error;
  ModelHelperResult result = kModelHelperUsage;
  if (command == "install" && args.size() == 3) {
    result = InstallModel(dir, kZenzMediumModel, args[2], &error);
  } else if (command == "remove" && args.size() == 2) {
    result = RemoveModel(dir, kZenzMediumModel, &error);
  } else if (command == "purge" && args.size() == 2) {
    result = PurgeDownloads(dir, &error);
  } else {
    error = "usage: mozc_zen_model_helper install SOURCE | remove | purge";
  }
  if (!error.empty()) {
    std::fprintf(stderr, "mozc_zen_model_helper: %s\n", error.c_str());
  }
  return result;
}
