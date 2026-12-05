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


#include "zen/zen_history.h"

#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <string>
#include <system_error>

#include "absl/log/log.h"

namespace mozc {
namespace zen {
namespace {

namespace sfs = std::filesystem;

// The request (its content is not used), and the request the engine took
// and is applying.
constexpr char kRequestFile[] = "clear_history_request";
constexpr char kTakenFile[] = "clear_history_request.taken";
// The same for Mozc's history only.
constexpr char kMozcRequestFile[] = "clear_mozc_history_request";
constexpr char kMozcTakenFile[] = "clear_mozc_history_request.taken";

bool WriteRequest(const std::string& profile_dir, const char* name,
                  const char* content) {
  const sfs::path path = sfs::path(profile_dir) / name;
  std::ofstream out(path, std::ios::trunc);
  out << content;
  out.close();
  if (!out) {
    LOG(ERROR) << "cannot write " << path;
    return false;
  }
  return true;
}

bool Requested(const std::string& profile_dir, const char* request,
               const char* taken) {
  std::error_code ec;
  return sfs::exists(sfs::path(profile_dir) / request, ec) ||
         sfs::exists(sfs::path(profile_dir) / taken, ec);
}

bool Apply(const std::string& profile_dir, const char* request_name,
           const char* taken_name, const std::function<bool()>& clear) {
  const sfs::path request = sfs::path(profile_dir) / request_name;
  const sfs::path taken = sfs::path(profile_dir) / taken_name;
  std::error_code ec;
  // Taken under another name first (atomically): a request written again
  // meanwhile is a new one, not removed with this one.
  if (sfs::exists(request, ec)) {
    sfs::rename(request, taken, ec);
    if (ec) {
      LOG(ERROR) << "cannot take " << request << ": " << ec.message();
      return false;
    }
  }
  if (!sfs::exists(taken, ec)) {
    return false;
  }
  if (!clear()) {
    LOG(ERROR) << "clearing the history failed; tried again next time";
    return false;
  }
  sfs::remove(taken, ec);
  if (ec) {
    LOG(ERROR) << "cannot remove " << taken << ": " << ec.message();
  }
  LOG(INFO) << "history cleared as asked";
  return true;
}

}  // namespace

bool RequestClearHistory(const std::string& profile_dir) {
  return WriteRequest(profile_dir, kRequestFile,
                      "clear the conversion and prediction history\n");
}

bool ClearHistoryRequested(const std::string& profile_dir) {
  return Requested(profile_dir, kRequestFile, kTakenFile);
}

bool ApplyClearHistoryRequest(const std::string& profile_dir,
                              const std::function<bool()>& clear) {
  return Apply(profile_dir, kRequestFile, kTakenFile, clear);
}

bool RequestClearMozcHistory(const std::string& profile_dir) {
  return WriteRequest(profile_dir, kMozcRequestFile,
                      "clear Mozc's history, keep zenz's learning\n");
}

bool ClearMozcHistoryRequested(const std::string& profile_dir) {
  return Requested(profile_dir, kMozcRequestFile, kMozcTakenFile);
}

bool ApplyClearMozcHistoryRequest(const std::string& profile_dir,
                                  const std::function<bool()>& clear) {
  return Apply(profile_dir, kMozcRequestFile, kMozcTakenFile, clear);
}

}  // namespace zen
}  // namespace mozc
